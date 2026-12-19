// The updater's thread and the window's: what an installation asks the app to
// do, with the sample services.
#include "page_test.h"

#include "app/pages/settings/sources.h"
#include "app/updates.h"
#include "platform/startup_notice.h"
#include "services/text.h"

#include <chrono>
#include <future>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace pagetest;
using Clock = std::chrono::steady_clock;
using Reply = std::optional<std::string>;

namespace {

bool g_relaunch = false;

// The answer to "may this be installed", as the updater's thread gets it.
// "stopped: ..." when it is told that the services did not end well.
Reply ask(Runtime& ui, const update::ShellHooks& hooks, const std::function<void()>& meanwhile = {})
{
  auto answer = std::async(std::launch::async, [&]() -> Reply {
    try {
      return hooks.prepareInstall();
    } catch (const std::exception& error) {
      return std::string("stopped: ") + error.what();
    }
  });
  if (meanwhile)
    meanwhile();
  const auto limit = Clock::now() + std::chrono::seconds(10);
  while (answer.wait_for(std::chrono::milliseconds(2)) != std::future_status::ready) {
    if (Clock::now() > limit) {
      CHECK(!"the updater waits forever");
      app::closeUpdates();
      break;
    }
    ui.step(0.02);
  }
  return answer.get();
}

void inApp(const std::string& scenario, const std::function<void(Runtime&, const update::ShellHooks&)>& test)
{
  const shardtest::TempDir data;
  // A build that was not installed: the service is there, and switched off.
  CHECK(app::openUpdates(services::fromPath(data.path), std::nullopt));
  app::provideUpdates();
  run(scenario, 1280, 800, [&](Runtime& ui) {
    g_relaunch = false;
    app::startUpdates(ui, [] { g_relaunch = true; });
    test(ui, app::updateHooks());
  });
}

void testState()
{
  inApp("idle", [](Runtime& ui, const update::ShellHooks& hooks) {
    const auto& source = *app::settings::sources().updates;
    CHECK_EQ(source.state().status, std::string("disabled"));
    contract::UpdateState state = source.state();
    state.status = "downloaded";
    state.mode = "installed";
    state.version = "9.9.9";
    state.revision += 1;
    std::async(std::launch::async, [&] { hooks.publish(state); }).get();
    CHECK_EQ(source.state().status, std::string("disabled")); // the window's thread has it later
    ui.step(0.02);
    CHECK_EQ(source.state().status, std::string("downloaded"));
    CHECK(visible(ui, ".update-notice"));

    contract::DevConsoleLine line;
    line.level = "updates";
    line.text = "From the updater";
    std::async(std::launch::async, [&] { hooks.console(line); }).get();
    ui.step(0.02);
    const auto history = app::services().diagnostics().consoleHistory();
    CHECK(!history.empty() && history.back().text == line.text && history.back().level == "updates");
  });
}

void testInstall()
{
  inApp("idle", [](Runtime& ui, const update::ShellHooks& hooks) {
    const update::Activity idle = hooks.activity();
    CHECK(!idle.recording && !idle.gameRunning);
    CHECK(!ask(ui, hooks));
    // It failed after the services have ended, so Shard starts again.
    hooks.installFailed();
    ui.step(0.02);
    CHECK(g_relaunch);
  });
  // The desktop being recorded all the time is no reason to wait.
  inApp("desktop", [](Runtime& ui, const update::ShellHooks& hooks) { CHECK(!ask(ui, hooks)); });
  inApp("replay", [](Runtime& ui, const update::ShellHooks& hooks) {
    CHECK(hooks.activity().gameRunning);
    CHECK_EQ(ask(ui, hooks).value_or("").substr(0, 16), std::string("Close your game "));
  });
  inApp("recording", [](Runtime& ui, const update::ShellHooks& hooks) {
    CHECK(hooks.activity().recording);
    CHECK_EQ(ask(ui, hooks).value_or("").substr(0, 19), std::string("Stop your recording"));
  });
  // A recording that starts between the click and the question counts.
  inApp("idle", [](Runtime& ui, const update::ShellHooks& hooks) {
    fakes().setScenario(services::FakeScenario::Recording);
    CHECK(ask(ui, hooks).has_value());
  });
}

void testQuestion()
{
  inApp("idle", [](Runtime& ui, const update::ShellHooks& hooks) {
    ui.router().go("settings", {{"section", "app"}});
    ui.step(0.1);
    click(ui, "#set-tray");
    ui.step(0.1);
    CHECK(visible(ui, ".save-bar"));
    CHECK_EQ(ask(ui, hooks).value_or("").substr(0, 19), std::string("Finish what is open"));
    CHECK(visible(ui, ".modal__panel"));
    CHECK(press(ui, "Discard"));
    ui.step(0.1);
    CHECK(!ask(ui, hooks));
  });
}

// Shard is closed while an installation wants to start. The window's thread
// waits for the updater's then, so nobody answers.
void testClosing()
{
  inApp("idle", [](Runtime& ui, const update::ShellHooks& hooks) {
    const auto start = Clock::now();
    CHECK_EQ(ask(ui, hooks, [] { app::closeUpdates(); }).value_or(""), std::string("Shard is closing."));
    CHECK(Clock::now() - start < std::chrono::seconds(2));
    // What was published late reaches nobody.
    hooks.publish({});
    hooks.quit();
    hooks.installFailed();
    ui.step(0.02);
    CHECK(!g_relaunch);
    CHECK_EQ(app::settings::sources().updates->state().status, std::string("disabled"));
    app::settings::sources().updates->perform(update::UpdateAction::Check);
    app::settings::sources().updates->dismiss();
  });
}

// The window shown while an update is prepared at the start; `folder` gets a
// picture of it. Windows only.
void testNotice([[maybe_unused]] const std::string& folder)
{
#ifdef _WIN32
  platform::StartupNotice notice;
  notice.show("Shard");
  notice.setText("Preparing your update\xe2\x80\xa6");
  const auto window = [] { return FindWindowW(L"ShardStartupNotice", nullptr); };
  const auto pump = [&](int ms) {
    const auto until = Clock::now() + std::chrono::milliseconds(ms);
    for (; Clock::now() < until; std::this_thread::sleep_for(std::chrono::milliseconds(10)))
      notice.pump();
  };
  pump(300);
  CHECK(!window()); // quick work shows nothing
  pump(900);
  const HWND shown = window();
  CHECK(shown && IsWindowVisible(shown));
  CHECK(GetForegroundWindow() != shown);
  RECT r{};
  GetClientRect(shown, &r);
  PixelImage image;
  image.width = r.right;
  image.height = r.bottom;
  image.rgba.resize(static_cast<size_t>(r.right) * r.bottom * 4);
  const HDC from = GetDC(shown), to = CreateCompatibleDC(from);
  const HBITMAP bitmap = CreateCompatibleBitmap(from, r.right, r.bottom);
  const HGDIOBJ old = SelectObject(to, bitmap);
  BitBlt(to, 0, 0, r.right, r.bottom, from, 0, 0, SRCCOPY);
  SelectObject(to, old);
  BITMAPINFO info{};
  info.bmiHeader = {sizeof info.bmiHeader, r.right, -r.bottom, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
  CHECK_EQ(GetDIBits(to, bitmap, 0, static_cast<UINT>(r.bottom), image.rgba.data(), &info, DIB_RGB_COLORS), static_cast<int>(r.bottom));
  DeleteObject(bitmap);
  DeleteDC(to);
  ReleaseDC(shown, from);
  for (size_t i = 0; i < image.rgba.size(); i += 4) {
    std::swap(image.rgba[i], image.rgba[i + 2]);
    image.rgba[i + 3] = 255;
  }
  CHECK(encodePng(folder + "/notice.png", image));
#endif
}

} // namespace

int main(int argc, char** argv)
{
  if (argc > 1) {
    testNotice(argv[1]);
    std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
    return shardtest::gFailures ? 1 : 0;
  }
  testState();
  testInstall();
  testQuestion();
  testClosing();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
