#include "app/app.h"

#include "app/bar.h"
#include "app/move.h"
#include "app/pages/pages.h"
#include "app/pages/settings/sources.h"
#include "app/shell.h"
#include "app/theme_catalog.h"
#include "app/updates.h"
#include "editor/clip_export.h"
#include "runtime/app_entry.h"
#include "runtime/runtime.h"
#include "platform/environment.h"
#include "platform/single_instance.h"
#include "platform/window.h"
#include "services/fake_services.h"
#include "services/real_services.h"
#include "services/text.h"
#include "themes/css/color.h"
#include "themes/theme_engine.h"
#include "update/installer_hooks.h"
#include "widgets/toast.h"

#include <cstdio>
#include <utility>

namespace shard::ui {

namespace app {

namespace {

struct State {
  Runtime* runtime = nullptr;
  std::unique_ptr<services::AppServices> services;
  std::unique_ptr<themes::ThemeEngine> themes;
  std::unique_ptr<Shell> shell;
  std::string path; // empty: nothing is kept
  nlohmann::json remembered = nlohmann::json::object();
  bool saving = false;
  double fixedNow = 0;
  std::vector<services::Subscription> subscriptions;
  runtime::TimerId timer = 0; // uses the services
  std::unique_ptr<platform::SingleInstance> instance;
  std::function<void()> showMove; // while the old app is being removed
  bool relaunch = false;
  std::vector<std::string> relaunchArgs;
  // Another data folder or a build from source: for trying things out, so an
  // installed old app stays. Only claimInstance() can say otherwise.
  bool trial = true;
};
State g_app;

void save()
{
  g_app.saving = false;
  std::string error;
  services::writeFileAtomic(g_app.path, g_app.remembered.dump(1), error);
}

} // namespace

services::AppServices& services() { return *g_app.services; }
themes::ThemeEngine& themes() { return *g_app.themes; }

double nowMs() { return g_app.fixedNow > 0 ? g_app.fixedNow : static_cast<double>(services::nowMs()); }

const nlohmann::json* detail::remembered(const std::string& key)
{
  const auto it = g_app.remembered.find(key);
  return it == g_app.remembered.end() ? nullptr : &*it;
}

void remember(const std::string& key, nlohmann::json value)
{
  nlohmann::json& slot = g_app.remembered[key];
  if (slot == value)
    return;
  slot = std::move(value);
  if (g_app.path.empty() || g_app.saving)
    return;
  g_app.saving = true;
  runtime::after(0.5, save);
}

void openSettings(const std::string& section) { g_app.runtime->router().go("settings", {{"section", section}}); }

void dragClipOut(Runtime& runtime, const std::string& id)
{
  const auto dragged = services().library().startDrag(id);
  if (!dragged)
    toast(dragged.error(), ToastKind::Error);
  if (!dragged || !dragged.value())
    return; // the button is still down and its release comes as usual
  // The system took the release. The pointer has to leave first, because for the
  // page it is still where the drag began, and letting go there is a click.
  runtime.later([&context = runtime.context()] {
    context.ProcessMouseLeave();
    context.ProcessMouseButtonUp(0, 0);
  });
}

} // namespace app

namespace app {

namespace {

// The popup over games is no part of the window, so it is told its colours.
void stylePopup()
{
  platform::PopupStyle style;
  const auto& variables = g_app.themes->variables();
  const auto take = [&](const char* name, platform::PopupColor& to) {
    const auto found = variables.find(name);
    const auto color = found == variables.end() ? std::nullopt : themes::css::parseColor(found->second);
    if (color)
      to = {static_cast<uint8_t>(color->r * 255 + 0.5), static_cast<uint8_t>(color->g * 255 + 0.5), static_cast<uint8_t>(color->b * 255 + 0.5), 255};
  };
  take("--bg-2", style.background);
  take("--stroke-3", style.border);
  take("--fg", style.text);
  take("--accent-2", style.accent);
  take("--rec", style.recording);
  take("--fg-3", style.neutral);
  g_app.services->system().setPopupStyle(style);
}

// The window's state for notifications, and what closing it means.
void connectWindow(Runtime& runtime)
{
  auto& services = *g_app.services;
  Window* window = runtime.window();
  if (!window)
    return;
  services.system().setMainWindow(window->renderTarget());
  g_app.timer = runtime::every(0.25, [window, last = std::make_shared<services::WindowState>()] {
    const auto& state = window->state();
    const services::WindowState now{state.visible, !state.visible, state.active};
    if (now != *last)
      g_app.services->system().setWindowState(*last = now);
  });
  // Closing the window keeps capturing in the tray, if the user wants that.
  runtime.onCloseRequest([window] {
    if (!g_app.services->settings().get().app.minimizeToTray || !g_app.services->system().hasTray())
      return g_app.services->system().quit(), false;
    window->hide();
    return false;
  });
  g_app.subscriptions.push_back(services.system().showWindow.subscribe([window] { window->show(true); }));
  g_app.subscriptions.push_back(services.system().withoutTray.subscribe([window] {
    if (!window->state().visible && !window->state().minimized)
      window->show(false);
  }));
  // The services end first: a recording is finished and taken into the
  // library before the loop stops.
  g_app.subscriptions.push_back(services.system().quitRequested.subscribe([&runtime, window] {
    const auto end = [&runtime, window] {
      window->hide(); // writing the last clip or recording can take a while
      g_app.services->shutdown([&runtime](const services::Status&) { runtime.quit(); });
    };
    // Whoever has a question needs the window, which may be in the tray.
    const auto askPages = [&runtime, window, end] {
      if (!runtime.router().mayQuit(end))
        window->show(true);
    };
    if (editor::keptExportMayQuit(askPages))
      askPages();
    else
      window->show(true);
  }));
}

} // namespace

// Sample runs and pictures show made-up data and may run beside anything.
bool usesSamples(const RuntimeOptions& options)
{
  return options.offscreen || (options.fixture.is_object() && options.fixture.contains("scenario"));
}

services::UserDataChoice userData(const RuntimeOptions& options)
{
  const std::string program = platform::executablePath();
  auto data = services::chooseUserData(services::fromPath(services::toPath(program).parent_path()));
  if (!options.userData.empty())
    data.folder = options.userData;
  return data;
}

void startRealServices(Runtime& runtime)
{
  const std::string appDir = services::fromPath(services::toPath(platform::executablePath()).parent_path());
  const auto data = userData(runtime.options());

  services::AppServicesOptions options;
  options.userDataDir = data.folder;
  options.appDir = appDir;
  // The folder that holds the fonts, sounds and icons.
  options.assetsDir = services::fromPath(runtime.files().resolve("sounds/Clip Sound.wav").parent_path().parent_path());
  options.version = services::appVersion();
  options.executor = runtime::post;
  // A copy for trying things out changes nothing outside its folder: the login
  // entry, for one, would be taken from an installed Shard. A build from source
  // also records only games from its own list, because it may run beside a game
  // someone is playing.
  options.machine = !g_app.trial;
  if (data.development)
    options.coreArgs = {"--user-games-only"};
  // After the program has let go of its data folder, or the new start would
  // find this one still there.
  options.relaunch = [] { g_app.relaunch = true; };
  g_app.services = services::createAppServices(std::move(options));
}

// Before the window's document is loaded, so nothing is drawn in other colours.
void startThemes(Runtime& runtime, bool sample)
{
  const std::string folder = sample ? runtime.options().userData : userData(runtime.options()).folder;
  themes::ThemeEngineOptions options;
  if (!folder.empty()) {
    options.themesDir = services::toPath(folder) / "Themes";
    options.cacheDir = services::toPath(folder) / "theme-cache";
  }
  options.appVersion = services::appVersion();
  if (!sample)
    options.transport = themes::createHttpsTransport();
  options.save = [](const std::string& id) {
    auto settings = services().settings().get();
    settings.appearance.theme = id;
    services().settings().save(std::move(settings));
  };
  g_app.themes = std::make_unique<themes::ThemeEngine>(runtime, std::move(options));
  g_app.subscriptions.push_back(themes().changed.subscribe(stylePopup));

  const std::string chosen = services().settings().get().appearance.theme;
  themes().show(runtime.options().theme.empty() ? chosen : runtime.options().theme, true);
  g_app.subscriptions.push_back(services().settings().changed.subscribe([last = chosen](const contract::Settings& settings) mutable {
    if (settings.appearance.theme == last)
      return;
    last = settings.appearance.theme;
    if (last != themes().active().meta.id)
      themes().show(last);
  }));
}

} // namespace app

bool claimInstance(RuntimeOptions& options, const std::vector<std::string>& args)
{
  using namespace app;
  if (usesSamples(options))
    return true;
  const auto data = userData(options);
  g_app.trial = data.development || !options.userData.empty();
  options.userData = data.folder;
  const auto kept = services::readTextFile(services::joinPath(options.userData, "settings.json"), 16 << 20);
  if (kept && !contract::loadSettingsText(*kept).app.hardwareAcceleration)
    options.software = true;
  // A second start brings the running one to the front.
  g_app.instance = platform::SingleInstance::claim(options.userData, args, [](std::vector<std::string> other) {
    runtime::post([uninstall = other == std::vector<std::string>{"--uninstall"}] {
      if (g_app.services && uninstall) {
        // It deletes what this one has open. The new start asks the user.
        g_app.relaunch = true;
        g_app.relaunchArgs = {"--uninstall"};
        g_app.services->system().quitRequested.emit();
      } else if (g_app.services)
        g_app.services->system().showWindow.emit();
      else if (g_app.showMove)
        g_app.showMove();
    });
  });
  if (!g_app.instance)
    return false;
  if (openUpdates(options.userData, options.updateFeed))
    return true;
  g_app.instance.reset();
  return false;
}

bool registerApp(Runtime& runtime)
{
  using namespace app;
  g_app.runtime = &runtime;
  for (const char* sheet : {"tokens", "base", "shell", "clip"})
    runtime.addStyle(std::string("rcss/") + sheet + ".rcss");
  const bool sample = usesSamples(runtime.options());
  // Before the services: they open the library and start capturing.
  if (!sample && !g_app.trial && !moveFromOldApp(runtime, runtime.options().userData, g_app.showMove))
    return false;
  if (!runtime.options().userData.empty()) {
    g_app.path = services::joinPath(runtime.options().userData, "ui-state.json");
    if (const auto text = services::readTextFile(g_app.path, 1 << 20))
      if (auto json = nlohmann::json::parse(*text, nullptr, false); json.is_object())
        g_app.remembered = std::move(json);
  }

  // Pictures and sample runs show made-up data; everything else is real.
  const auto scenario = runtime.fixture().is_object() ? runtime.fixture().find("scenario") : runtime.fixture().end();
  if (sample) {
    services::FakeOptions options;
    options.executor = runtime::post;
    if (scenario != runtime.fixture().end() && scenario->is_string())
      options.scenario = services::fakeScenarioFromName(*scenario).value_or(options.scenario);
    if (runtime.options().offscreen)
      options.now = g_app.fixedNow = 1'797'511'500'000; // 17 December 2026, so pictures do not change
    auto fake = services::createFakeServices(std::move(options));
    if (!runtime.options().offscreen)
      g_app.timer = runtime::every(1, [fake = fake.get()] { fake->tick(1); });
    g_app.services = std::move(fake);
  } else {
    startRealServices(runtime);
  }

  startThemes(runtime, sample);
  registerBar();
  registerCapturePage(runtime);
  registerLibraryPage(runtime);
  registerGamesPage(runtime);
  registerSettingsPage(runtime);
  registerConsolePage(runtime);
  registerEditorPage(runtime);
  if (!sample) {
    provideUpdates();
    settings::provide(themeCatalog(*g_app.themes));
  }
  g_app.shell = std::make_unique<Shell>(runtime);
  g_app.shell->load();
  if (!sample)
    connectWindow(runtime);
  g_app.subscriptions.push_back(app::services().system().toast.subscribe([](const services::Toast& message) {
    toast(message.text, message.kind == services::ToastKind::Error ? ToastKind::Error : ToastKind::Info, {}, message.detail);
  }));
  if (const std::string& problem = app::themes().error(); !problem.empty())
    toast("There was a problem with your theme", ToastKind::Error, {}, problem);
  g_app.services->start();
  if (!sample && !g_app.trial)
    update::offerUninstallChoices();
  if (!sample)
    startUpdates(runtime, [] { g_app.relaunch = true; });
  runtime.router().go("capture");
  return true;
}

void releaseApp()
{
  app::g_app.subscriptions.clear();
  runtime::cancelTimer(std::exchange(app::g_app.timer, 0));
  app::closeUpdates();
  // The pages hear about the end of capturing while services() still works.
  if (app::g_app.services)
    services::finishAppServices(*app::g_app.services);
  // So do their last steps, such as stopping a sound.
  if (app::g_app.shell)
    app::g_app.runtime->router().closeAll();
  editor::stopKeptExport(); // a page that just closed may have left one
  app::g_app.shell.reset();
  app::settings::releaseSources();
  app::g_app.themes.reset();
  app::g_app.services.reset();
  if (app::g_app.saving) // its timer will not run any more
    app::save();
  app::g_app.instance.reset(); // last: the next start may take over now
  if (std::exchange(app::g_app.relaunch, false)) {
    std::string error;
    if (!platform::relaunch(app::g_app.relaunchArgs, error))
      std::fprintf(stderr, "shard: could not start again: %s\n", error.c_str());
  }
}

} // namespace shard::ui
