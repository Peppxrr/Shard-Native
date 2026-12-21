#include "runtime/runtime.h"

#include "render/image_decode.h"
#include "runtime/elements/element.h"
#include "runtime/elements/icon.h"
#include "runtime/elements/image.h"
#include "runtime/fonts.h"
#include "runtime/memory.h"
#include "runtime/size_classes.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/StreamMemory.h>
#ifdef SHARD_UI_SOURCE_ASSETS
#include <RmlUi/Debugger.h>
#endif

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace shard::ui {

namespace {

constexpr double kTrimAfter = 1.5;        // seconds without a new frame
constexpr double kReleaseAfter = 3;       // out of sight; a short trip to the tray costs nothing
constexpr double kUnloadAfter = 30;       // in the tray

std::filesystem::path findAssets()
{
#ifdef SHARD_UI_SOURCE_ASSETS
  // Development builds read the source tree, so RML and RCSS edits need no build.
  if (std::error_code ec; std::filesystem::exists(SHARD_UI_SOURCE_ASSETS, ec))
    return SHARD_UI_SOURCE_ASSETS;
#endif
  const char* base = SDL_GetBasePath();
  const std::filesystem::path exe = std::filesystem::u8path(base ? base : "");
  std::error_code ec;
  if (const auto installed = exe / ".." / "share" / "shard" / "assets"; !std::filesystem::exists(exe / "assets", ec) && std::filesystem::exists(installed, ec))
    return installed;
  return exe / "assets";
}

Uint32 wakeEvent()
{
  static const Uint32 type = SDL_RegisterEvents(1);
  return type;
}

Runtime* g_current = nullptr;

} // namespace

struct Runtime::Shared {
  System system;
  Files files;
  std::vector<std::string> styles;
  std::map<std::string, Rml::SharedPtr<Rml::StyleSheetContainer>> styleCache;
  Theme theme;
  std::vector<std::unique_ptr<Runtime>> others; // windows beside the main one
  Runtime* current = nullptr;
  int nextId = 1;
  bool sdl = false, rml = false;
  bool inRml = false; // RmlUi is on the stack; do not call into it again
  std::filesystem::file_time_type newestFile{};

  void enter(Runtime* window)
  {
    current = g_current = window;
    system.setWindow(window ? window->window_.get() : nullptr, window ? &window->textInput_ : nullptr);
  }
};

Runtime::Scope::Scope(Runtime& window) : shared_(window.shared_), before_(shared_.current) { shared_.enter(&window); }
Runtime::Scope::~Scope() { shared_.enter(before_); }

// Runs an action that enters RmlUi. The system can call back into the window in
// the middle of one, for example when a click handler maximises it.
template <class F> void Runtime::dispatch(F&& action)
{
  const Scope scope(*this);
  const bool outer = std::exchange(shared_.inRml, true);
  action();
  shared_.inRml = outer;
  dirty_ = true;
}

Runtime::Runtime(const RuntimeOptions& options)
    : options_(options), own_(std::make_unique<Shared>()), shared_(*own_), main_(this), router_(*this)
{
}

Runtime::Runtime(Runtime& main, WindowSetup setup)
    : options_(main.options_), shared_(main.shared_), main_(&main), setup_(std::move(setup)), id_(shared_.nextId++), router_(*this)
{
}

Runtime::~Runtime()
{
  if (own_)
    closeOthers();
  closing_ = true; // nothing below may come back through the window
  alive_.reset();  // nor run a task that still waits for what goes first
  if (window_)
    window_->hide();
  if (context_) {
    const Scope scope(*this);
    router_.closeAll();
    shellListeners_.clear();
    while (!owned_.empty())
      owned_.pop_back();
    rootListeners_.clear();
    scrollBars_.reset();
  }
  if (!own_) {
    if (context_) {
      context_->UnloadAllDocuments();
      context_->Update();
      Rml::RemoveContext(context_->GetName());
    }
    return;
  }
  ImageElement::trimCache();
  runtime::detail::stopTimers(); // what they look after is gone
  if (shared_.rml) {
    runtime::detail::run();
    Rml::Shutdown();
  }
  runtime::detail::stop();
  shared_.styleCache.clear();
  renderer_.reset();
  shared_.enter(nullptr);
  window_.reset();
  if (shared_.sdl)
    SDL_Quit();
}

std::unique_ptr<Runtime> Runtime::create(const RuntimeOptions& options, std::string& error)
{
  std::unique_ptr<Runtime> runtime(new Runtime(options));
  if (!runtime->start(error))
    return nullptr;
  return runtime;
}

bool Runtime::start(std::string& error)
{
  files().setRoot(options_.assets.empty() ? findAssets() : options_.assets);
  if (options_.offscreen) {
    shared_.system.useManualClock();
  } else {
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    // Closing the window may only hide it.
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
    SDL_SetHint(SDL_HINT_APP_NAME, "Shard");
    SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition"); // text in the making stands in the field itself
    Window::prepare();
    if (!SDL_Init(SDL_INIT_VIDEO)) {
      error = SDL_GetError();
      return false;
    }
    shared_.sdl = true;
  }
  WindowOptions window;
  window.title = "Shard";
  window.width = options_.windowWidth;
  window.height = options_.windowHeight;
  if (!options_.userData.empty())
    window.placementFile = options_.userData + "/window.json";
  if (!startWindow(std::move(window), error))
    return false;

  runtime::detail::start(
      [this] {
        if (!shared_.sdl)
          return;
        SDL_Event event = {};
        event.type = wakeEvent();
        SDL_PushEvent(&event);
      },
      [this] { return shared_.system.GetElapsedTime(); },
      {[this] { return shared_.current ? shared_.current->id_ : 0; },
       [this](int id) {
         Runtime* window = this;
         for (const auto& other : shared_.others)
           if (other->id_ == id)
             window = other.get();
         shared_.enter(window);
       }});

  Rml::SetSystemInterface(&shared_.system);
  Rml::SetFileInterface(&shared_.files);
  Rml::SetTextInputHandler(&shared_.system);
  Rml::SetRenderInterface(&renderer_->rml());
  if (!Rml::Initialise()) {
    error = "RmlUi failed to start";
    return false;
  }
  shared_.rml = true;
  registerElements();
  loadFonts(files().resolve("fonts/Inter.ttf").parent_path());
  if (!startContext(error))
    return false;
#ifdef SHARD_UI_SOURCE_ASSETS
  if (options_.dev) {
    Rml::Debugger::Initialise(context_);
    files().changes(shared_.newestFile);
    runtime::every(0.4, [this] {
      if (const auto changed = files().changes(shared_.newestFile); changed.styles || changed.others)
        reload(changed.others);
    });
  }
#endif
  return true;
}

bool Runtime::startWindow(WindowOptions window, std::string& error)
{
  RendererOptions graphics;
  graphics.software = options_.software;
  graphics.opengl = options_.opengl;
  graphics.background = window.background = shared_.theme.background;
  if (options_.offscreen) {
    width_ = std::max(1, options_.width);
    height_ = std::max(1, options_.height);
    scale_ = options_.scale;
  } else {
    window.opengl = Renderer::preparesOpenGl(graphics);
    window_ = Window::create(window, *this, error);
    if (!window_)
      return false;
    width_ = window_->width();
    height_ = window_->height();
    scale_ = window_->scale();
    graphics.window = window_->sdl();
  }
  shared_.enter(isMainWindow() ? this : shared_.current);
  graphics.width = width_;
  graphics.height = height_;
  renderer_ = isMainWindow() ? Renderer::create(graphics, error) : main_->renderer_->createSibling(graphics, error);
  if (!renderer_)
    return false;
  displayChanged();
  return true;
}

bool Runtime::startContext(std::string& error)
{
  context_ = Rml::CreateContext(isMainWindow() ? "main" : setup_.name, {width_, height_});
  if (!context_) {
    error = "RmlUi has no context";
    return false;
  }
  context_->SetDensityIndependentPixelRatio(scale_);
  scrollBars_ = std::make_unique<ScrollBars>(*context_);
  addRootListeners();
  context_->SetDefaultScrollBehavior(options_.offscreen ? Rml::ScrollBehavior::Instant : Rml::ScrollBehavior::Smooth, 1.f);
  return true;
}

// --- windows -----------------------------------------------------------------

Runtime* Runtime::openWindow(WindowSetup setup, std::string& error)
{
  for (const auto& other : shared_.others)
    if (other->setup_.name == setup.name && !other->closing_) {
      if (other->window_)
        other->window_->show(true);
      return other.get();
    }
  std::unique_ptr<Runtime> added(new Runtime(*main_, std::move(setup)));
  Runtime* window = added.get();
  const WindowSetup& wanted = window->setup_;
  window->options_.width = static_cast<int>(static_cast<float>(wanted.width) * options_.scale);
  window->options_.height = static_cast<int>(static_cast<float>(wanted.height) * options_.scale);
  WindowOptions native;
  native.title = wanted.title;
  native.width = wanted.width;
  native.height = wanted.height;
  native.minWidth = wanted.minWidth;
  native.minHeight = wanted.minHeight;
  native.systemFrame = wanted.systemFrame;
  if (!options_.userData.empty())
    native.placementFile = options_.userData + "/" + wanted.name + "-window.json";
  if (!window->startWindow(std::move(native), error) || !window->startContext(error))
    return nullptr;
  shared_.others.push_back(std::move(added));
  {
    const Scope scope(*window);
    if (wanted.build)
      wanted.build(*window);
    // Later: showing draws the first frame, and this may be a click handler.
    window->later([window] {
      if (window->window_ && !window->closing_)
        window->window_->show(true);
    });
  }
  return window;
}

void Runtime::closeWindow()
{
  if (isMainWindow())
    return quit();
  if (closing_)
    return;
  closing_ = true;
  if (window_)
    window_->hide();
  runtime::post([] {}); // the loop removes it
}

void Runtime::later(std::function<void()> task)
{
  runtime::post([alive = std::weak_ptr(alive_), task = std::move(task)] {
    if (!alive.expired())
      task();
  });
}

void Runtime::closeOthers()
{
  for (const auto& other : shared_.others)
    other->closeWindow();
  removeClosed();
}

void Runtime::removeClosed()
{
  auto& others = shared_.others;
  for (size_t i = 0; i < others.size();) {
    if (!others[i]->closing_) {
      ++i;
      continue;
    }
    std::unique_ptr<Runtime> gone = std::move(others[i]);
    others.erase(others.begin() + static_cast<ptrdiff_t>(i));
    const auto closed = std::move(gone->setup_.closed);
    gone.reset();
    if (main_->window_ && !main_->window_->state().visible)
      main_->releaseAt_ = 0; // fonts and pictures were still in use
    if (closed)
      closed();
  }
}

std::vector<Runtime*> Runtime::windows()
{
  std::vector<Runtime*> all = {main_};
  for (const auto& other : shared_.others)
    if (!other->closing_)
      all.push_back(other.get());
  return all;
}

Runtime& Runtime::current() { return *g_current; }

Files& Runtime::files() { return shared_.files; }
const System& Runtime::system() const { return shared_.system; }
std::shared_ptr<void> Runtime::hideCursor() { return shared_.system.hideCursor(); }
std::shared_ptr<void> Runtime::keepScreenOn() { return shared_.system.keepScreenOn(); }

// --- shell and styles --------------------------------------------------------

void Runtime::addStyle(const std::string& path)
{
  auto& styles = shared_.styles;
  if (std::find(styles.begin(), styles.end(), path) != styles.end())
    return;
  styles.push_back(path);
  for (Runtime* window : windows())
    window->stylesDirty_ = window->dirty_ = true;
}

void Runtime::setTheme(Theme theme)
{
  const Theme before = std::exchange(shared_.theme, std::move(theme));
  const Theme& now = shared_.theme;
  if (now.overlays != before.overlays)
    clearFileCaches(); // any file may now come from somewhere else
  files().setOverlays(now.overlays);
  IconElement::setColored(now.coloredIcons);
  for (Runtime* window : windows()) {
    if (window->document_)
      for (const auto& [name, value] : before.attributes)
        if (!now.attributes.count(name))
          window->document_->RemoveAttribute(name);
    if (window->window_)
      window->window_->setBackground(now.background);
    window->renderer_->setBackground(now.background);
    window->stylesDirty_ = window->dirty_ = true;
  }
  // Later: this may be a click on something inside the document. Only the main
  // window has the shell that a theme may replace.
  if (now.shell != before.shell && !main_->shellPath_.empty())
    runtime::post([main = main_, shell = now.shell] {
      if (shell == main->shared_.theme.shell)
        main->loadShell(main->shellPath_, main->shellReady_);
    });
}

void Runtime::clearFileCaches()
{
  shared_.styleCache.clear();
  Rml::Factory::ClearStyleSheetCache();
  Rml::ReleaseTextures();
  IconElement::forgetAll();
}

void Runtime::applyStyles()
{
  stylesDirty_ = false;
  if (!document_)
    return;
  auto combined = Rml::MakeShared<Rml::StyleSheetContainer>();
  for (const std::string& path : shared_.styles) {
    auto& sheet = shared_.styleCache[path];
    if (!sheet)
      sheet = Rml::Factory::InstanceStyleSheetFile(path);
    if (sheet)
      combined->MergeStyleSheetContainer(*sheet);
  }
  const Theme& theme = shared_.theme;
  if (!theme.rcss.empty()) {
    Rml::StreamMemory stream(reinterpret_cast<const Rml::byte*>(theme.rcss.data()), theme.rcss.size());
    stream.SetSourceURL(theme.source);
    if (const auto sheet = Rml::Factory::InstanceStyleSheetStream(&stream))
      combined->MergeStyleSheetContainer(*sheet);
  }
  document_->SetStyleSheetContainer(std::move(combined));
  if (theme.name.empty())
    document_->RemoveAttribute("data-theme");
  else
    document_->SetAttribute("data-theme", theme.name);
  for (const auto& [name, value] : theme.attributes)
    document_->SetAttribute(name, value);
}

bool Runtime::loadShell(const std::string& path, std::function<void(Rml::ElementDocument&)> ready)
{
  const Scope scope(*this);
  shellPath_ = path;
  shellReady_ = std::move(ready);
  closeDocument();
  unloaded_ = false;
  {
    // LoadDocument() lays the document out once; the styles have to be there by
    // then.
    Listeners early;
    early.add(context_->GetRootElement(), "load", [this](Rml::Event& event) {
      document_ = event.GetTargetElement()->GetOwnerDocument();
      applyStyles();
    }, true);
    const Rml::String& shell = shared_.theme.shell;
    document_ = shell.empty() || !isMainWindow() ? context_->LoadDocument(path) : context_->LoadDocumentFromMemory(shell, path);
  }
  if (!document_)
    return false;
  document_->SetAttribute("data-shard-theme-api", "1");
  applyWindowState();
  shellListeners_.add(document_, "click", [this](Rml::Event& event) {
    for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode()) {
      if (e->HasAttribute("disabled"))
        return;
      if (const auto page = e->GetAttribute<Rml::String>("data-shard-nav", ""); !page.empty() && router_.has(page)) {
        router_.go(page);
        return;
      }
      if (const auto button = e->GetAttribute<Rml::String>("data-window-button", ""); !button.empty() && window_) {
        // Later: changing the window draws a frame, which must not happen in
        // the middle of an event.
        later([this, button] {
          if (button == "minimize")
            window_->minimize();
          else if (button == "maximize")
            window_->toggleMaximize();
          else if (button == "close" && (!closeRequest_ || closeRequest_()))
            closeWindow();
        });
        return;
      }
    }
  });
  for (const auto& hook : shellHooks_)
    hook(*document_);
  if (shellReady_)
    shellReady_(*document_);
  document_->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
  router_.remount();
  dirty_ = true;
  return true;
}

void Runtime::addRootListeners()
{
  Rml::Element* root = context_->GetRootElement();
  rootListeners_.add(root, "keydown", [this](Rml::Event& event) {
    for (size_t i = keyFilters_.size(); i-- > 0;)
      if (const auto filter = i < keyFilters_.size() ? keyFilters_[i].lock() : nullptr; filter && (*filter)(event)) {
        event.StopImmediatePropagation();
        return;
      }
    if (shortcuts_.handle(event, keyRepeated_))
      event.StopImmediatePropagation();
  }, true);
  // To RmlUi `disabled` is only a style.
  for (const char* name : {"click", "dblclick"})
    rootListeners_.add(root, name, [](Rml::Event& event) {
      for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode())
        if (e->HasAttribute("disabled") || e->GetAttribute<Rml::String>("data-loading", "") == "true") {
          event.StopImmediatePropagation();
          return;
        }
    }, true);
}

// New styles alone leave the pages as they are: scrolled, with their dialogs
// and what was typed.
void Runtime::reload(bool documents)
{
  clearFileCaches();
  Rml::Factory::ClearTemplateCache();
  for (Runtime* window : windows()) {
    window->stylesDirty_ = window->dirty_ = true;
    if (documents && !window->shellPath_.empty() && !window->unloaded_)
      window->loadShell(window->shellPath_, window->shellReady_);
  }
}

void Runtime::applyWindowState()
{
  if (!document_)
    return;
  const WindowState state = window_ ? window_->state() : WindowState{.visible = true, .active = true};
  if (!state.active && window_)
    shared_.system.finishComposition();
  document_->SetAttribute("data-window-state", state.fullscreen ? "fullscreen" : state.maximized ? "maximized" : "normal");
  document_->SetAttribute("data-window-active", state.active || !window_ ? "true" : "false");
  document_->SetAttribute("data-window-frame", window_ && window_->systemFrame() ? "system" : "page");
  document_->SetAttribute("data-platform", SDL_GetPlatform()[0] == 'W' ? "windows" : "linux");
}

// --- frames ------------------------------------------------------------------

std::shared_ptr<void> Runtime::onFrame(FrameCallback callback)
{
  auto handle = std::make_shared<FrameCallback>(std::move(callback));
  frameCallbacks_.push_back(handle);
  dirty_ = true;
  return handle;
}

std::shared_ptr<void> Runtime::onLayout(FrameCallback callback)
{
  auto handle = std::make_shared<FrameCallback>(std::move(callback));
  layoutCallbacks_.push_back(handle);
  dirty_ = true;
  return handle;
}

std::shared_ptr<void> Runtime::onKey(KeyFilter filter)
{
  auto handle = std::make_shared<KeyFilter>(std::move(filter));
  std::erase_if(keyFilters_, [](const auto& f) { return f.expired(); });
  keyFilters_.push_back(handle);
  return handle;
}

void Runtime::applySizeClasses()
{
  auto set = [](Rml::Element* element, const char* name, const char* value) {
    if (element->GetAttribute<Rml::String>(name, "") != value)
      element->SetAttribute(name, value);
  };
  if (document_) {
    set(document_, "data-width", sizeClass(kWidthClasses, static_cast<float>(width_) / scale_));
    set(document_, "data-height", sizeClass(kHeightClasses, static_cast<float>(height_) / scale_));
  }
}

bool Runtime::settleContainers()
{
  bool changed = false;
  for (BoxElement* box : BoxElement::takeResized(context_))
    changed = box->settle(scale_) || changed;
  return changed;
}

void Runtime::updateLayout()
{
  if (context_->GetDensityIndependentPixelRatio() != scale_) {
    context_->SetDensityIndependentPixelRatio(scale_);
    // RmlUi computes lengths written in dp again, but not those that come from
    // a var(), as all tokens do. Those would keep the old scale until something
    // styles their element again, such as the pointer moving over it. New style
    // sheets style every element again.
    stylesDirty_ = true;
  }
  if (stylesDirty_)
    applyStyles();
  if (context_->GetDimensions() != Rml::Vector2i(width_, height_))
    context_->SetDimensions({width_, height_});
  applySizeClasses();
  settleContainers();
  context_->Update();
  // A container learns its size from the layout, and its size class may change
  // the layout again. Nested containers settle one level per round. Lists and
  // popovers place themselves here too.
  for (int round = 0; round < 5; ++round) {
    bool changed = settleContainers();
    std::erase_if(layoutCallbacks_, [](const auto& c) { return c.expired(); });
    for (const auto& weak : std::vector(layoutCallbacks_))
      if (const auto callback = weak.lock())
        changed = (*callback)() || changed;
    if (!changed)
      break;
    context_->Update();
  }
}

FrameResult Runtime::drawFrame(bool force)
{
  if (shared_.inRml || !context_ || !renderer_) {
    dirty_ = true;
    return FrameResult::Skipped;
  }
  if (unloaded_ && !loadShell(shellPath_, shellReady_))
    return FrameResult::Skipped;
  const Scope scope(*this);
  const double start = shared_.system.GetElapsedTime();
  lastDraw_ = start;
  dirty_ = false;

  bool again = false;
  std::erase_if(frameCallbacks_, [](const auto& c) { return c.expired(); });
  for (const auto& weak : std::vector(frameCallbacks_))
    if (const auto callback = weak.lock())
      again = (*callback)() || again;

  shared_.inRml = true;
  updateLayout();
  renderer_->resize(width_, height_);
  renderer_->beginFrame();
  context_->Render();
  shared_.inRml = false;
  const FrameResult result = renderer_->endFrame(force);

  const double delay = again ? 0 : context_->GetNextUpdateDelay();
  nextUpdate_ = std::isfinite(delay) ? start + delay : kNever;
  lastUnchanged_ = result != FrameResult::Presented;
  if (result == FrameResult::Presented) {
    lastPresent_ = start;
    trimmed_ = false;
  }
  return result;
}

// Until this window has something to do.
double Runtime::waitSeconds()
{
  const double time = shared_.system.GetElapsedTime();
  double wait = kNever;
  if (window_->state().visible) {
    double frame = dirty_ ? 0 : nextUpdate_ - time;
    // Presenting paces the loop. A frame that changed nothing does not present,
    // so without this a fast mouse would make it spin.
    if (lastUnchanged_)
      frame = std::max(frame, lastDraw_ + framePeriod_ - time);
    wait = std::min(wait, frame);
    if (!trimmed_)
      wait = std::min(wait, lastPresent_ + kTrimAfter - time);
  } else {
    wait = std::min(releaseAt_, unloadAt_) - time;
  }
  return std::max(0.0, wait);
}

void Runtime::releaseHiddenResources()
{
  releaseAt_ = kNever;
  renderer_->releaseDevice();
  for (const Runtime* window : windows())
    if (window->window_->state().visible)
      return;
  ImageElement::trimCache();
  Rml::ReleaseFontResources();
  returnFreeMemory();
}

bool Runtime::unload()
{
  unloadAt_ = kNever;
  if (unloaded_ || !document_)
    return true;
  const Scope scope(*this);
  if (shared_.inRml || !router_.mayUnload() || std::any_of(unloadQuestions_.begin(), unloadQuestions_.end(), [](const auto& may) { return !may(); })) {
    unloadAt_ = shared_.system.GetElapsedTime() + kUnloadAfter;
    return false;
  }
  closeDocument();
  unloaded_ = true;
  clearFileCaches();
  Rml::Factory::ClearTemplateCache();
  returnFreeMemory();
  return true;
}

void Runtime::closeDocument()
{
  router_.closeAll();
  shellListeners_.clear();
  if (document_) {
    document_->Close();
    context_->Update(); // closing is deferred until here
  }
  document_ = nullptr;
}

bool Runtime::runTasks()
{
  if (shared_.inRml)
    return false;
  const bool ran = runtime::detail::run();
  if (ran)
    for (Runtime* window : windows())
      window->dirty_ = true;
  return ran;
}

void Runtime::pumpEvents()
{
  SDL_Event event;
  SDL_Event lastMotion = {};
  auto deliver = [this](const SDL_Event& e) {
    if (e.type == SDL_EVENT_QUIT)
      return quit();
    const SDL_Window* target = SDL_GetWindowFromEvent(&e);
    for (Runtime* window : windows())
      if (window->window_->sdl() == target)
        return window->handle(e);
  };
  auto flush = [&] {
    if (lastMotion.type)
      deliver(lastMotion);
    lastMotion.type = 0;
  };
  while (SDL_PollEvent(&event)) {
    // Only where the pointer ended up matters.
    if (event.type == SDL_EVENT_MOUSE_MOTION) {
      if (lastMotion.motion.windowID != event.motion.windowID)
        flush();
      lastMotion = event;
      continue;
    }
    flush();
    if (event.type != wakeEvent())
      deliver(event);
  }
  flush();
  for (Runtime* window : windows())
    window->window_->update();
}

// One round of the loop: draw if there is something to draw, give back what is
// not needed.
void Runtime::turn()
{
  const double time = shared_.system.GetElapsedTime();
  if (window_->state().visible) {
    if ((dirty_ || nextUpdate_ <= time) && !(lastUnchanged_ && time < lastDraw_ + framePeriod_ * 0.9))
      drawFrame(false);
    if (!trimmed_ && time >= lastPresent_ + kTrimAfter) {
      renderer_->trim();
      trimmed_ = true;
    }
  } else {
    if (time >= releaseAt_)
      releaseHiddenResources();
    if (time >= unloadAt_)
      unload();
  }
}

int Runtime::run()
{
  running_ = true;
  if (options_.hidden)
    releaseAt_ = unloadAt_ = shared_.system.GetElapsedTime() + kReleaseAfter; // nobody has seen anything yet
  else
    window_->show(options_.activate);
  while (running_) {
    removeClosed();
    double wait = runtime::detail::untilNextTimer();
    for (Runtime* window : windows())
      wait = std::min(wait, window->waitSeconds());
    if (wait > 0) {
      const double ms = std::ceil(wait * 1000);
      SDL_WaitEventTimeout(nullptr, ms > 1e9 ? -1 : static_cast<Sint32>(ms));
    } else {
      // Wait for the display first: input read afterwards is as fresh as it can be.
      for (Runtime* window : windows())
        if (window->window_->state().visible)
          window->renderer_->waitForFrame();
    }
    pumpEvents();
    runTasks();
    for (Runtime* window : windows())
      if (running_ && !window->closing_)
        window->turn();
  }
  for (Runtime* window : windows())
    window->window_->savePlacement();
  closeOthers(); // while the app their pages belong to is still there
  return exitCode_;
}

void Runtime::quit(int code)
{
  main_->exitCode_ = code;
  main_->running_ = false;
}

// --- input -------------------------------------------------------------------

void Runtime::handle(const SDL_Event& event)
{
  const float density = SDL_GetWindowPixelDensity(window_->sdl());
  auto pixels = [density](float v) { return static_cast<int>(std::floor(v * density)); };
  auto button = [](Uint8 b) { return b == SDL_BUTTON_LEFT ? 0 : b == SDL_BUTTON_RIGHT ? 1 : b == SDL_BUTTON_MIDDLE ? 2 : b - 1; };
  const int modifiers = toRmlModifiers(SDL_GetModState());

  switch (event.type) {
  case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
    const Scope scope(*this);
    if (!closeRequest_ || closeRequest_())
      closeWindow();
    break;
  }
  case SDL_EVENT_WINDOW_EXPOSED: dirty_ = true; break;
  case SDL_EVENT_WINDOW_MOUSE_LEAVE: dispatch([&] { context_->ProcessMouseLeave(); }); break;
  case SDL_EVENT_MOUSE_MOTION:
    dispatch([&] { pointerMoved(pixels(event.motion.x), pixels(event.motion.y), modifiers); });
    break;
  case SDL_EVENT_MOUSE_BUTTON_DOWN:
  case SDL_EVENT_MOUSE_BUTTON_UP:
    dispatch([&] {
      pointerMoved(pixels(event.button.x), pixels(event.button.y), modifiers);
      if (event.button.down) {
        shared_.system.finishComposition();
        context_->ProcessMouseButtonDown(button(event.button.button), modifiers);
      } else {
        context_->ProcessMouseButtonUp(button(event.button.button), modifiers);
      }
    });
    break;
  case SDL_EVENT_MOUSE_WHEEL:
    // Shift turns a plain wheel sideways, as everywhere else.
    dispatch([&] {
      Rml::Vector2f delta(event.wheel.x, -event.wheel.y);
      if ((modifiers & Rml::Input::KM_SHIFT) && delta.x == 0)
        std::swap(delta.x, delta.y);
      if (const auto left = scrollBars_->wheel(delta))
        context_->ProcessMouseWheel(*left, modifiers);
    });
    break;
  case SDL_EVENT_KEY_DOWN: {
    const Rml::Input::KeyIdentifier key = toRmlKey(event.key.key);
#ifdef SHARD_UI_SOURCE_ASSETS
    if (options_.dev && isMainWindow() && key == Rml::Input::KI_F8) {
      Rml::Debugger::SetVisible(!Rml::Debugger::IsVisible());
      dirty_ = true;
      break;
    }
#endif
    keyRepeated_ = event.key.repeat;
    dispatch([&] {
      const bool propagating = context_->ProcessKeyDown(key, modifiers);
      if (propagating && (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER))
        context_->ProcessTextInput('\n');
    });
    break;
  }
  case SDL_EVENT_KEY_UP: dispatch([&] { context_->ProcessKeyUp(toRmlKey(event.key.key), modifiers); }); break;
  case SDL_EVENT_TEXT_INPUT: dispatch([&] { context_->ProcessTextInput(Rml::String(event.text.text)); }); break;
  case SDL_EVENT_TEXT_EDITING: dispatch([&] { shared_.system.editText(event.edit); }); break;
  default: break;
  }
}

// --- window ------------------------------------------------------------------

WindowArea Runtime::areaAt(int x, int y)
{
  if (closing_ || shared_.inRml || !document_)
    return WindowArea::Client;
  for (Rml::Element* e = context_->GetElementAtPoint(Rml::Vector2f(Rml::Vector2i(x, y))); e; e = e->GetParentNode()) {
    if (e->GetAttribute<Rml::String>("data-window-button", "") == "maximize")
      return WindowArea::MaximizeButton;
    if (const auto region = e->GetAttribute<Rml::String>("data-app-region", ""); !region.empty())
      return region == "drag" ? WindowArea::Drag : WindowArea::Client;
    // Controls inside a drag area work without being marked.
    if (e->GetTagName() == "button" || e->GetTagName() == "input" || e->HasAttribute("data-shard-nav") ||
        e->GetComputedValues().tab_index() == Rml::Style::TabIndex::Auto)
      return WindowArea::Client;
  }
  return WindowArea::Client;
}

void Runtime::windowResized(int width, int height, float scale)
{
  width_ = width;
  height_ = height;
  scale_ = scale;
  dirty_ = true;
  if (!closing_ && window_ && window_->state().visible)
    drawFrame(true);
}

void Runtime::windowStateChanged(const WindowState& state)
{
  if (closing_)
    return;
  const Scope scope(*this);
  dirty_ = true;
  if (!state.active)
    dragAreaPressed();
  const double time = shared_.system.GetElapsedTime();
  releaseAt_ = state.visible ? kNever : std::min(releaseAt_, time + kReleaseAfter);
  unloadAt_ = state.visible || state.minimized ? kNever : std::min(unloadAt_, time + kUnloadAfter);
  if (shared_.inRml)
    later([this] { applyWindowState(); });
  else
    applyWindowState();
}

void Runtime::displayChanged()
{
  if (closing_ || !window_ || !renderer_)
    return;
  if (!shared_.inRml)
    renderer_->displayChanged();
  const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_->sdl()));
  framePeriod_ = mode && mode->refresh_rate > 20 ? 1.0 / static_cast<double>(mode->refresh_rate) : 1.0 / 60;
}

void Runtime::modalTick()
{
  if (closing_)
    return;
  runTasks();
  for (Runtime* window : windows())
    if (!shared_.inRml && window->window_->state().visible && (window->dirty_ || window->nextUpdate_ <= shared_.system.GetElapsedTime())) {
      window->renderer_->waitForFrame();
      window->drawFrame(false);
    }
}

void Runtime::dragAreaPressed()
{
  if (closing_ || !pointerElsewhere_)
    return;
  const Scope scope(*this);
  later([this] { pointerElsewhere_(); });
}

void Runtime::pointerMoved(int x, int y, int modifiers)
{
  context_->ProcessMouseMove(x, y, modifiers);
  scrollBars_->pointerMoved({x, y});
}

void Runtime::framePointerMoved(int x, int y)
{
  if (!closing_ && !shared_.inRml)
    dispatch([&] { pointerMoved(x, y, toRmlModifiers(SDL_GetModState())); });
}

void Runtime::framePointerLeft()
{
  if (!closing_ && !shared_.inRml)
    dispatch([&] { context_->ProcessMouseLeave(); });
}

void Runtime::framePointerButton(bool down)
{
  if (closing_ || shared_.inRml)
    return;
  dispatch([&] {
    const int modifiers = toRmlModifiers(SDL_GetModState());
    if (down)
      context_->ProcessMouseButtonDown(0, modifiers);
    else
      context_->ProcessMouseButtonUp(0, modifiers);
  });
}

// --- offscreen ---------------------------------------------------------------

void Runtime::step(double seconds)
{
  main_->removeClosed();
  shared_.system.advance(seconds);
  runTasks();
  for (Runtime* window : windows())
    window->drawFrame(true);
}

bool Runtime::screenshot(const std::string& path, std::string& error)
{
  // Loads, transitions and image fades have to finish. Real time passes for
  // worker threads, simulated time for animations.
  const Uint64 deadline = SDL_GetTicks() + 10000;
  int calm = 0;
  for (int frame = 0; frame < 2000 && calm < 4 && SDL_GetTicks() < deadline; ++frame) {
    step(1.0 / 60);
    const bool still = renderer_->stats().framesPresented > 0 && nextUpdate_ > shared_.system.GetElapsedTime() && !dirty_ && runtime::detail::quiet();
    calm = still ? calm + 1 : 0;
    if (!runtime::detail::quiet())
      SDL_Delay(2);
  }
  PixelImage image;
  if (!renderer_->readPixels(image)) {
    error = "nothing was drawn";
    return false;
  }
  if (!encodePng(path, image)) {
    error = "cannot write " + path;
    return false;
  }
  return true;
}

} // namespace shard::ui
