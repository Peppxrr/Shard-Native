// Opens real windows for a few seconds, so it does not belong to the quick
// tests. Windows checks what only a real window can show.
#include "platform/placement.h"
#include "runtime/runtime.h"
#include "test_util.h"
#include "widgets/player.h"
#include "widgets/widgets.h"

#include <RmlUi/Core/Elements/ElementFormControlInput.h>

#include <SDL3/SDL.h>

// The Linux window can stand in for the other one on Windows.
#if defined(_WIN32) && !defined(SHARD_UI_SDL_WINDOW)
#define WINDOWS_WINDOW
#include <windows.h>

#include <imm.h>
#endif

#include <cmath>
#include <vector>

using namespace shard::ui;

namespace {

bool gOpenGl = false;

struct Step {
  double after; // seconds since the step before
  std::function<void()> action;
};

// Runs the steps inside the real event loop, then leaves it.
void play(Runtime& ui, std::vector<Step> steps)
{
  auto all = std::make_shared<std::vector<Step>>(std::move(steps));
  auto next = std::make_shared<std::function<void(size_t)>>();
  *next = [&ui, all, next](size_t i) {
    if (i == all->size())
      return ui.quit();
    runtime::after((*all)[i].after, [all, next, i] {
      (*all)[i].action();
      (*next)(i + 1);
    });
  };
  (*next)(0);
  ui.run();
  *next = {};
}

SDL_Rect rect(Runtime& ui)
{
  SDL_Rect r = {};
  SDL_GetWindowPosition(ui.window()->sdl(), &r.x, &r.y);
  SDL_GetWindowSize(ui.window()->sdl(), &r.w, &r.h);
  return r;
}

// With the border around it, which is what a saved place means.
SDL_Rect frame(Runtime& ui)
{
#ifdef WINDOWS_WINDOW
  RECT r = {};
  GetWindowRect(static_cast<HWND>(ui.window()->renderTarget()), &r);
  return {r.left, r.top, r.right - r.left, r.bottom - r.top};
#else
  return rect(ui);
#endif
}

bool same(const SDL_Rect& a, const SDL_Rect& b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }

bool coversDisplay(Runtime& ui)
{
  SDL_Rect display = {};
  SDL_GetDisplayBounds(SDL_GetDisplayForWindow(ui.window()->sdl()), &display);
  const SDL_Rect r = rect(ui);
  if (!same(r, display))
    std::fprintf(stderr, "window %d,%d %dx%d, display %d,%d %dx%d\n", r.x, r.y, r.w, r.h, display.x, display.y, display.w, display.h);
  return same(r, display);
}

std::unique_ptr<Runtime> open(const std::filesystem::path& folder)
{
  RuntimeOptions options;
  options.assets = SHARD_TEST_ASSETS;
  options.userData = folder.string();
  options.activate = false;
  options.opengl = gOpenGl;
  std::string error;
  auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return nullptr;
  }
  registerWidgets(*ui);
  for (const char* sheet : {"rcss/tokens.rcss", "rcss/base.rcss", "rcss/shell.rcss"})
    ui->addStyle(sheet);
  CHECK(ui->loadShell("rml/gallery-shell.rml"));
  return ui;
}

// The system's own idea of the pointer, if it is over this window.
bool pointerGone(Runtime& ui)
{
#ifdef WINDOWS_WINDOW
  CURSORINFO info = {};
  info.cbSize = sizeof info;
  if (GetCursorInfo(&info) && WindowFromPoint(info.ptScreenPos) == static_cast<HWND>(ui.window()->renderTarget()))
    return info.hCursor == nullptr;
#else
  (void)ui;
#endif
  return !SDL_CursorVisible();
}

Placement saved(const std::filesystem::path& folder) { return readPlacement((folder / "window.json").string()).value_or(Placement{}); }

// On every monitor of this PC: the same pixels when nothing changed, the same
// size to the eye when the scale did.
void testPlacement(const std::filesystem::path& folder)
{
  const std::string file = (folder / "window.json").string();
  int count = 0;
  SDL_Init(SDL_INIT_VIDEO);
  SDL_DisplayID* ids = SDL_GetDisplays(&count);
  std::vector<DisplayArea> displays(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    SDL_GetDisplayUsableBounds(ids[i], &displays[static_cast<size_t>(i)].work);
    displays[static_cast<size_t>(i)].scale = SDL_GetDisplayContentScale(ids[i]);
  }
  SDL_free(ids);

  // Read before the window opens, so nothing on the PC has touched it yet.
  for (const DisplayArea& display : displays) {
    std::printf("monitor %d,%d %dx%d, scale %.2f\n", display.work.x, display.work.y, display.work.w, display.work.h, display.scale);
    const SDL_Rect there = {display.work.x + 100, display.work.y + 60, 760, 560};
    for (const float scale : {display.scale, 0.f, display.scale * 2}) {
      writePlacement(file, {there, {}, scale, false});
      const auto ui = open(folder);
      if (!ui)
        return;
      CHECK_EQ(ui->scale(), display.scale);
      if (scale <= display.scale)
        CHECK(same(frame(*ui), there));
      else // half of it, but not below the smallest size
        CHECK(frame(*ui).x == there.x && frame(*ui).w < there.w && frame(*ui).h < there.h);
    }

    // Maximised there, through the tray, and back in the next session.
    writePlacement(file, {there, {}, display.scale, true});
    const auto covers = [&](Runtime& ui) {
      const SDL_Rect r = rect(ui);
      return ui.window()->state().maximized && displayOf(r, displays).work.x == display.work.x && r.w >= display.work.w;
    };
    for (int session = 0; session < 2; ++session) {
      const auto ui = open(folder);
      play(*ui, {{0.3, [&] { CHECK(covers(*ui)); ui->window()->hide(); }},
                 {0.2, [&] { ui->window()->show(false); }},
                 {0.3, [&] { CHECK(covers(*ui)); }}});
      ui->window()->savePlacement();
      CHECK(saved(folder).maximized && same(saved(folder).normal, there) && saved(folder).scale == display.scale);
    }
  }

  // The monitor goes while the window is in the tray. Checked at once: programs
  // that arrange windows move it again a quarter of a second later.
#ifdef WINDOWS_WINDOW
  writePlacement(file, {{200, 150, 760, 560}, {}, 0, false});
  const auto ui = open(folder);
  const auto wanted = [&](bool maximized) {
    if (ui->window()->state().maximized != maximized)
      ui->window()->toggleMaximize();
  };
  const auto comesBack = [&](bool maximized) {
    ui->window()->hide();
    SetWindowPos(static_cast<HWND>(ui->window()->renderTarget()), nullptr, 30000, 20000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(frame(*ui).x == 30000);
    ui->window()->show(false);
    const SDL_Rect r = frame(*ui), work = displayOf(r, displays).work;
    CHECK(SDL_HasRectIntersection(&r, &work) && ui->window()->state().maximized == maximized);
    CHECK(maximized ? r.w >= work.w : r.w < work.w && r.x >= work.x && r.y >= work.y);
  };
  play(*ui, {{1.2, [&] { wanted(false); }},
             {0.2, [&] { comesBack(false); }},
             {0.5, [&] { wanted(true); }},
             {0.3, [&] { comesBack(true); }}});
#endif
}

void testFullscreen(const std::filesystem::path& folder)
{
  shardtest::writeFile(folder / "window.json", R"({"x":200,"y":150,"width":760,"height":560,"maximized":false})");
  const auto ui = open(folder);
  if (!ui)
    return;
  Window* window = ui->window();
  PlayerElement* player = nullptr;
  SDL_Rect before = {}, zoomed = {};
  play(*ui, {
      // Something on some PCs puts a new window back to where the last one of
      // the same kind was, up to half a second after it opened.
      {1.2, [&] {
         if (window->state().maximized)
           window->toggleMaximize();
       }},
      {0.2, [&] {
         player = static_cast<PlayerElement*>(ui->document()->QuerySelector("main")->AppendChild(ui->document()->CreateElement("shard-player")));
         player->setState(PlayerElement::State::Ready);
         before = rect(*ui);
         player->setFullscreen(true);
       }},
      {0.4, [&] {
         CHECK(window->state().fullscreen && coversDisplay(*ui));
         CHECK(!ui->system().cursorHidden() && SDL_CursorVisible());
         CHECK(SDL_ScreenSaverEnabled());
         player->setPlaying(true);
         CHECK(!SDL_ScreenSaverEnabled());
       }},
      {3.5, [&] {
         CHECK(coversDisplay(*ui));
         CHECK(ui->system().cursorHidden() && pointerGone(*ui));
         player->setPlaying(false);
         CHECK(!ui->system().cursorHidden() && SDL_CursorVisible() && SDL_ScreenSaverEnabled());
         player->setFullscreen(false);
       }},
      {0.3, [&] {
         CHECK(!window->state().fullscreen && !window->state().maximized);
         CHECK(same(rect(*ui), before));
         window->toggleMaximize();
       }},
      {0.4, [&] {
         zoomed = rect(*ui);
         CHECK(window->state().maximized);
         window->setFullscreen(true);
       }},
      {0.4, [&] {
         CHECK(coversDisplay(*ui));
         window->setFullscreen(false);
       }},
      {0.4, [&] {
         CHECK(window->state().maximized && same(rect(*ui), zoomed));
         window->toggleMaximize();
       }},
      {0.4, [&] {
         CHECK(same(rect(*ui), before));
         // Leaving full screen in the tray must not show the window.
         window->setFullscreen(true);
         window->hide();
         window->setFullscreen(false);
         CHECK(!window->state().visible);
         window->show(false);
       }},
      {0.3, [&] { CHECK(window->state().visible && same(rect(*ui), before)); }},
  });
  CHECK_EQ(ui->problems(), 0);
}

// What SDL sends while an input method composes text, in the same order.
void compose(Runtime& ui, const char* text, int start, int length)
{
  SDL_Event event = {};
  event.type = SDL_EVENT_TEXT_EDITING;
  event.edit.windowID = SDL_GetWindowID(ui.window()->sdl());
  event.edit.text = text;
  event.edit.start = start;
  event.edit.length = length;
  SDL_PushEvent(&event);
}

void type(Runtime& ui, const char* text)
{
  SDL_Event event = {};
  event.type = SDL_EVENT_TEXT_INPUT;
  event.text.windowID = SDL_GetWindowID(ui.window()->sdl());
  event.text.text = text;
  SDL_PushEvent(&event);
}

// Whether the system hands the keys of this window to an input method, and
// where that method puts its list.
bool inputMethod(Runtime& ui, SDL_Rect* list = nullptr)
{
#ifdef WINDOWS_WINDOW
  const HWND window = static_cast<HWND>(ui.window()->renderTarget());
  const HIMC context = ImmGetContext(window);
  CANDIDATEFORM form = {};
  if (context && ImmGetCandidateWindow(context, 0, &form) && list)
    *list = {form.ptCurrentPos.x, form.rcArea.top, form.rcArea.right - form.rcArea.left, form.rcArea.bottom - form.rcArea.top};
  ImmReleaseContext(window, context);
  return context != nullptr;
#else
  if (list)
    SDL_GetTextInputArea(ui.window()->sdl(), list, nullptr);
  return SDL_TextInputActive(ui.window()->sdl());
#endif
}

void testInputMethod(const std::filesystem::path& folder)
{
  shardtest::writeFile(folder / "window.json", R"({"x":200,"y":150,"width":760,"height":560,"maximized":false})");
  const auto ui = open(folder);
  if (!ui)
    return;
  Rml::ElementFormControlInput* field = nullptr;
  SDL_Rect list = {}, first = {};
  const auto value = [&] { return field->GetValue(); };
  const auto caret = [&] {
    int start = 0, end = 0;
    field->GetSelection(&start, &end, nullptr);
    return std::pair(start, end);
  };
  play(*ui, {
      {1.2, [&] {
         CHECK(!inputMethod(*ui)); // shortcuts work with every keyboard
         const Runtime::Scope scope(*ui);
         field = static_cast<Rml::ElementFormControlInput*>(ui->document()->QuerySelector("main")->AppendChild(ui->document()->CreateElement("input")));
         field->SetAttribute("type", "text");
         field->SetProperty("width", "300dp");
         field->SetAttribute("value", "abcd");
       }},
      {0.2, [&] {
         const Runtime::Scope scope(*ui);
         field->Focus();
         field->SetSelectionRange(2, 2);
         CHECK(inputMethod(*ui, &first));
         const auto box = field->GetAbsoluteOffset(Rml::BoxArea::Border);
         CHECK(first.x > box.x && first.x < box.x + 60);
         CHECK(first.y < box.y + field->GetOffsetHeight() && first.y + first.h > box.y);
         compose(*ui, "ni", 2, 0);
       }},
      {0.2, [&] {
         CHECK_EQ(value(), "abnicd");
         CHECK(caret() == std::pair(4, 4));
         CHECK(inputMethod(*ui, &list) && same(list, first)); // stays where the text began
         compose(*ui, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", 2, 1); // the last of three is being converted
       }},
      {0.2, [&] {
         CHECK_EQ(value(), "ab\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e" "cd");
         CHECK(caret() == std::pair(4, 5));
         CHECK(inputMethod(*ui, &list) && list.x > first.x + 10);
         compose(*ui, "", 0, 0);
         type(*ui, "\xe6\x97\xa5");
       }},
      {0.2, [&] {
         CHECK_EQ(value(), "ab\xe6\x97\xa5" "cd");
         CHECK(caret() == std::pair(3, 3));
         compose(*ui, "x", 1, 0);
       }},
      // A click ends a composition and keeps its text; what the input method
      // says afterwards must not touch it.
      {0.2, [&] {
         CHECK_EQ(value(), "ab\xe6\x97\xa5xcd");
         const auto at = field->GetAbsoluteOffset(Rml::BoxArea::Content);
         SDL_Event event = {};
         event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
         event.button.windowID = SDL_GetWindowID(ui->window()->sdl());
         event.button.down = true;
         event.button.button = SDL_BUTTON_LEFT;
         event.button.x = at.x + 1;
         event.button.y = at.y + 5;
         SDL_PushEvent(&event);
         compose(*ui, "", 0, 0);
         event.type = SDL_EVENT_MOUSE_BUTTON_UP;
         event.button.down = false;
         SDL_PushEvent(&event);
       }},
      {0.2, [&] {
         CHECK_EQ(value(), "ab\xe6\x97\xa5xcd");
         CHECK(caret() == std::pair(0, 0));
         CHECK(inputMethod(*ui));
         compose(*ui, "y", 1, 0);
       }},
      {0.2, [&] {
         CHECK_EQ(value(), "yab\xe6\x97\xa5xcd");
         const Runtime::Scope scope(*ui);
         field->Blur();
         CHECK(!inputMethod(*ui));
         compose(*ui, "", 0, 0);
       }},
      {0.2, [&] { CHECK_EQ(value(), "yab\xe6\x97\xa5xcd"); }},
  });
  CHECK_EQ(ui->problems(), 0);
}

void requestClose(Runtime& ui)
{
#ifdef WINDOWS_WINDOW
  PostMessageW(static_cast<HWND>(ui.window()->renderTarget()), WM_CLOSE, 0, 0); // Alt+F4
#else
  SDL_Event event = {};
  event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
  event.window.windowID = SDL_GetWindowID(ui.window()->sdl());
  SDL_PushEvent(&event);
#endif
}

void testSecondWindow(const std::filesystem::path& folder)
{
  shardtest::writeFile(folder / "window.json", R"({"x":200,"y":150,"width":760,"height":560,"maximized":false})");
  const auto ui = open(folder);
  if (!ui)
    return;
  int closes = 0;
  std::string error;
  Runtime* second = nullptr;
  uint64_t frames = 0;
  WindowSetup setup;
  setup.name = "second";
  setup.title = "Shard test, second window";
  setup.width = 500;
  setup.height = 360;
  setup.build = [](Runtime& window) {
    registerWidgets(window);
    window.loadShell("rml/gallery-shell.rml");
    window.router().add("gallery", [] {
      class Page : public View {
        std::string source() const override { return "rml/library.rml"; }
      };
      return std::make_unique<Page>();
    });
  };
  setup.closed = [&] { ++closes; };
  ui->onCloseRequest([&] {
    ui->window()->hide();
    return false;
  });
  play(*ui, {
      {1.2, [&] {
         CHECK((second = ui->openWindow(setup, error)) != nullptr);
         // At once, before a window manager has its say. The frame around the
         // page belongs to the size.
         const int width = static_cast<int>(500 * second->scale());
         CHECK(rect(*second).w <= width && rect(*second).w > width - 40);
       }},
      {1.2, [&] {
         CHECK(second->window()->state().visible && !second->window()->state().maximized);
         CHECK(second->renderer().stats().framesPresented > 0);
         requestClose(*ui); // to the tray
       }},
      // The main window lets go of its part after a while, the other draws on.
      {3.5, [&] {
         CHECK(!ui->window()->state().visible && !ui->renderer().hasDevice());
         CHECK(second->renderer().hasDevice());
         frames = second->renderer().stats().framesPresented;
         second->document()->SetProperty("background-color", "#204060");
       }},
      {0.3, [&] {
         CHECK_EQ(second->renderer().stats().framesPresented, frames + 1);
         CHECK_EQ(closes, 0);
         requestClose(*second);
       }},
      {0.5, [&] {
         CHECK_EQ(closes, 1);
         CHECK(std::filesystem::exists(folder / "second-window.json"));
         ui->window()->show(false);
       }},
      {0.5, [&] {
         CHECK(ui->renderer().hasDevice());
         CHECK(ui->openWindow(setup, error) != nullptr); // left open at the end
       }},
      {0.5, [&] {}},
  });
  CHECK_EQ(closes, 2);
  CHECK_EQ(ui->problems(), 0);
}

} // namespace

// `shard_ui_window_tests [gl] [placement|fullscreen|input|second]`. Opens windows
// that do not take the focus; with gl they are drawn with OpenGL.
int main(int argc, char** argv)
{
  if (argc > 1 && std::string_view(argv[1]) == "gl") {
    gOpenGl = true;
    --argc;
    ++argv;
  }
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "no display: %s\n", SDL_GetError());
    return 77;
  }
  SDL_Quit();
  {
    const shardtest::TempDir folder("shard-window-test-");
    const std::string only = argc > 1 ? argv[1] : "";
    if (only.empty() || only == "placement")
      testPlacement(folder.path);
    if (only.empty() || only == "fullscreen")
      testFullscreen(folder.path);
    if (only.empty() || only == "input")
      testInputMethod(folder.path);
    if (only.empty() || only == "second")
      testSecondWindow(folder.path);
  }
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
