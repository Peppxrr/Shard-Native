// What the user is told and where, the popup's picture, starting with the
// system, one instance per folder, and finding icons. Nothing is left behind:
// the startup entry goes to a registry key (or folder) of its own.
#include "tests.h"

#include "platform/autostart.h"
#include "platform/environment.h"
#include "platform/popup.h"
#include "platform/single_instance.h"
#include "platform/threads.h"
#include "services/icon_service.h"
#include "services/image_file.h"
#include "services/library_query.h"
#include "services/notifier.h"
#include "services/text.h"

#include "shard/contract/settings.h"

#include "fakes.h"

#include <future>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace shard::ui::services;
using namespace shard::ui;
using namespace std::chrono_literals;
using nlohmann::json;
using platform::PopupKind;

namespace {

struct Audience {
  Audience()
  {
    settings.hotkeys = {{"a", "Save", "F8", "save_clip", 30, "sec"}};
    NotifierOptions options;
    options.settings = [this]() -> const shard::contract::Settings& { return settings; };
    options.popup = [this](const platform::PopupMessage& message) {
      popups.push_back(message.text);
      kinds.push_back(message.kind);
    };
    options.system = [this](const std::string& text) { system.push_back(text); };
    options.toast = [this](const Toast& toast) { toasts.push_back(toast); };
    options.warn = [this](const std::string& text) { warnings.push_back(text); };
    options.after = [this](std::chrono::milliseconds, Task task) { timers.push_back(std::move(task)); };
    options.hotkeysReachElevated = [this] { return covered; };
    options.elevationMatters = true;
    notifier = std::make_unique<Notifier>(std::move(options));
    notifier->setWindow({true, false, true});
  }
  void fire()
  {
    for (const auto& task : std::exchange(timers, {}))
      task();
  }

  shard::contract::Settings settings = shard::contract::makeDefaultSettings();
  std::unique_ptr<Notifier> notifier;
  std::vector<std::string> popups, system, warnings;
  std::vector<PopupKind> kinds;
  std::vector<Toast> toasts;
  std::vector<Task> timers;
  bool covered = false;
};

using Texts = std::vector<std::string>;

void testNotifier()
{
  Audience a;
  a.notifier->coreEvent("clip.saved", {{"path", "x"}, {"requestedSec", 30}}, 0);
  CHECK(a.popups == Texts{"Saved last 30 seconds"});
  a.notifier->coreEvent("recording.state", {{"active", true}}, 0);
  a.notifier->coreEvent("recording.state", {{"active", false}, {"path", "y"}}, 0);
  CHECK(a.popups.size() == 3 && a.popups[1] == "Recording started" && a.popups[2] == "Recording stopped");
  CHECK(a.kinds[1] == PopupKind::Recording && a.kinds[2] == PopupKind::RecordingStopped);

  // Switching back to the same game within seconds is not news.
  a.popups.clear();
  const json game = {{"kind", "game"}, {"name", "Minecraft"}};
  a.notifier->coreEvent("capture.subject", game, 1000);
  a.notifier->coreEvent("capture.subject", {{"kind", "monitor"}, {"name", "Desktop"}}, 2000);
  a.notifier->coreEvent("capture.subject", game, 3000);
  CHECK(a.popups == Texts{"Switched capture to Minecraft"});
  a.notifier->coreEvent("capture.subject", game, 9000);
  CHECK_EQ(a.popups.size(), size_t{2});

  // System notifications stay away while the window shows the same thing.
  a.popups.clear();
  a.settings.app.notificationStyle = "windows";
  a.notifier->coreEvent("clip.saved", {{"requestedSec", 60}}, 0);
  CHECK(a.popups.empty() && a.system.empty() && a.toasts.size() == 1);
  a.notifier->coreEvent("recording.state", {{"active", true}}, 0);
  CHECK(a.system.empty());
  a.notifier->setWindow({true, false, false});
  a.notifier->coreEvent("clip.saved", {{"requestedSec", 60}}, 0);
  a.notifier->coreEvent("recording.state", {{"active", true}}, 0);
  CHECK(a.system == Texts({savedClipNotice(60), "Recording started"}));
  a.settings.app.notificationStyle = "off";
  a.notifier->coreEvent("clip.saved", {{"requestedSec", 60}}, 0);
  CHECK(a.popups.empty() && a.system.size() == 2 && a.toasts.size() == 1);

  a.notifier->coreEvent("error", {{"code", "STORAGE_FULL"}, {"message", "disk"}}, 0);
  CHECK(a.toasts.size() == 2 && a.toasts[1].kind == ToastKind::Error && !a.toasts[1].text.empty());
}

// "Saving clip..." only for saves that take noticeably long, once per batch.
void testSlowSaves()
{
  Audience a;
  a.notifier->coreEvent("clip.queued", {{"request", 1}}, 0);
  CHECK_EQ(a.timers.size(), size_t{1});
  a.notifier->coreEvent("clip.saved", {{"request", 1}, {"requestedSec", 30}}, 0);
  a.fire();
  CHECK(a.popups == Texts{"Saved last 30 seconds"});

  a.popups.clear();
  a.notifier->coreEvent("clip.queued", {{"request", 2}}, 0);
  a.notifier->coreEvent("clip.queued", {{"request", 3}}, 0);
  CHECK_EQ(a.timers.size(), size_t{1});
  a.fire();
  CHECK(a.popups == Texts{"Saving 2 clips\xe2\x80\xa6"});
  a.notifier->coreEvent("clip.saved", {{"request", 2}, {"requestedSec", 30}}, 0);
  a.notifier->coreEvent("clip.saved", {{"request", 3}, {"requestedSec", 30}}, 0);
  a.notifier->coreEvent("clip.queued", {{"request", 4}}, 0);
  CHECK_EQ(a.timers.size(), size_t{1}); // a new batch may say it again
}

void testElevatedWarning()
{
  Audience a;
  const json game = {{"exe", "Game.exe"}, {"name", "Game"}, {"known", true}, {"elevated", true}};
  a.notifier->coreEvent("game.changed", game, 0);
  a.notifier->coreEvent("game.changed", game, 1);
  CHECK(a.popups.size() == 1 && a.warnings.size() == 1); // once per game
  Audience covered;
  covered.covered = true;
  covered.notifier->coreEvent("game.changed", game, 0);
  Audience none;
  none.settings.hotkeys.clear();
  none.notifier->coreEvent("game.changed", game, 0);
  CHECK(covered.popups.empty() && none.popups.empty());
}

void testPopup()
{
  const platform::PopupOptions options{joinPath(joinPath(SHARD_UI_ASSETS, "fonts"), "Inter.ttf"), false};
  const platform::PopupStyle style;
  const auto small = drawPopup({"Saved last 30 seconds", PopupKind::Clip}, style, options, 1);
#ifdef _WIN32
  CHECK(small.height == 44 && small.width > 150 && small.width < 300);
#endif
  if (small.width == 0)
    return; // shown as system notifications here
  const auto large = drawPopup({"Saved last 30 seconds", PopupKind::Clip}, style, options, 2);
  CHECK(large.height == 88 && std::abs(large.width - 2 * small.width) < 8);
  const auto wide = drawPopup({std::string(300, 'w'), PopupKind::Capture}, style, options, 1);
  CHECK(wide.width > 500 && wide.width <= 560);
  CHECK_EQ(int{small.bgra[3]}, 0); // round corner
  const size_t middle = (size_t(small.width) * 4 + 8) * 4;
  CHECK(small.bgra[middle] == style.background.b && small.bgra[middle + 3] == 255);
  if (const char* folder = std::getenv("SHARD_TEST_PICTURES")) {
    const std::pair<const char*, platform::PopupMessage> examples[] = {
        {"clip", {"Saved last 30 seconds", PopupKind::Clip}},
        {"recording", {"Recording started", PopupKind::Recording}},
        {"stopped", {"Recording stopped", PopupKind::RecordingStopped}},
        {"capture", {"Switched capture to Counter-Strike 2", PopupKind::Capture}},
        {"long", {"Shortcuts can't reach A Game With A Remarkably Long Name (runs as admin)", PopupKind::Capture}}};
    std::string error;
    for (const auto& [name, message] : examples)
      CHECK(writePng(drawPopup(message, style, options, 2), joinPath(folder, std::string("popup-") + name + ".png"), error));
  }

#ifdef _WIN32
  // The window itself: there for a moment, without taking the focus.
  const HWND focus = GetForegroundWindow();
  const auto popup = platform::createPopup(options);
  popup->show({"Saved last 30 seconds", PopupKind::Clip});
  HWND window = nullptr;
  for (int i = 0; i < 100 && !(window && IsWindowVisible(window)); ++i) {
    Sleep(10);
    window = FindWindowW(L"ShardPopup", nullptr);
  }
  DWORD owner = 0;
  GetWindowThreadProcessId(window, &owner);
  CHECK(window && IsWindowVisible(window) && owner == GetCurrentProcessId());
  CHECK(GetForegroundWindow() != window && (focus == nullptr || GetForegroundWindow() == focus));
  const LONG_PTR flags = GetWindowLongPtrW(window, GWL_EXSTYLE);
  CHECK((flags & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_LAYERED)) == (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_LAYERED));
  popup->show({"Recording started", PopupKind::Recording}); // takes its place
#endif
}

void testAutostart()
{
#ifdef _WIN32
  platform::Autostart entry{"C:\\Program Files\\Shard\\shard.exe", {"--minimized"}, {}};
  const std::wstring root = L"Software\\ShardTest" + std::to_wstring(platform::currentProcessId());
  entry.location = fromPath(std::filesystem::path(root));
  struct Cleanup {
    std::wstring root;
    ~Cleanup() { RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str()); }
  } cleanup{root};
#else
  shardtest::TempDir temp;
  platform::Autostart entry{"/opt/Shard/shard", {"--minimized"}, fromPath(temp.path)};
#endif
  CHECK(!platform::autostartEnabled(entry));
  platform::setAutostart(entry, true, true);
  CHECK(platform::autostartEnabled(entry));
#ifdef _WIN32
  wchar_t command[256] = {};
  DWORD bytes = sizeof(command);
  RegGetValueW(HKEY_CURRENT_USER, (root + L"\\Run").c_str(), L"com.shard.app", RRF_RT_REG_SZ, nullptr, command, &bytes);
  CHECK(std::wstring(command) == L"\"C:\\Program Files\\Shard\\shard.exe\" --minimized");
  // Switched off in Task Manager: a normal start leaves it like that.
  const BYTE off[12] = {3};
  RegSetKeyValueW(HKEY_CURRENT_USER, (root + L"\\Explorer\\StartupApproved\\Run").c_str(), L"com.shard.app", REG_BINARY, off,
                  sizeof(off));
  platform::setAutostart(entry, true, false);
  CHECK(!platform::autostartEnabled(entry));
  platform::setAutostart(entry, true, true);
  CHECK(platform::autostartEnabled(entry));
#endif
  platform::setAutostart(entry, false, false);
  CHECK(!platform::autostartEnabled(entry));
  platform::setAutostart(entry, false, false); // already gone
}

void testSingleInstance()
{
  shardtest::TempDir temp;
  const std::string folder = fromPath(temp.path);
  std::mutex mutex;
  std::vector<std::vector<std::string>> received;
  const auto handler = [&](std::vector<std::string> args) {
    const std::lock_guard lock(mutex);
    received.push_back(std::move(args));
  };
  auto first = platform::SingleInstance::claim(folder, {}, handler);
  CHECK(first != nullptr);
  CHECK(!platform::SingleInstance::claim(folder, {"--route", "library?clip=\xc3\xa4"}, {}));
  CHECK(!platform::SingleInstance::claim(folder + "/", {}, {}));
  for (int i = 0; i < 200; ++i) {
    std::this_thread::sleep_for(5ms);
    const std::lock_guard lock(mutex);
    if (received.size() == 2)
      break;
  }
  {
    const std::lock_guard lock(mutex);
    CHECK(received.size() == 2 && received[0] == Texts({"--route", "library?clip=\xc3\xa4"}));
  }
  first.reset();
  CHECK(platform::SingleInstance::claim(folder, {}, handler) != nullptr);
}

void testEnvironment()
{
  CHECK_EQ(platform::executablePath(), servicestest::testExecutable());
  const auto programs = platform::runningPrograms();
  const std::string own = lowerText(fileName(platform::executablePath()));
  const auto self = std::find_if(programs.begin(), programs.end(), [&](const auto& program) { return program.exe == own; });
  CHECK(self != programs.end());
  if (self != programs.end())
    CHECK_EQ(lowerText(fileName(platform::programPath(self->pid))), own);
  CHECK(std::is_sorted(programs.begin(), programs.end(), [](const auto& a, const auto& b) { return a.exe < b.exe; }));
  CHECK(platform::regionName().size() >= 2);
  const auto time = platform::formatLocalTime(1'797'511'500'000);
  CHECK(time.year == 2026 && time.date.find("2026") != std::string::npos && time.monthDay.find("2026") == std::string::npos);
  CHECK(time.date.find("17") != std::string::npos && time.time.find(':') != std::string::npos);
  std::printf("dates look like: %s | %s | %s (%s)\n", time.date.c_str(), time.monthDay.c_str(), time.time.c_str(),
              platform::regionName().c_str());
}

void testIconCandidates()
{
  CHECK_EQ(desktopExecProgram("env MANGOHUD=1 /usr/bin/Prismlauncher %U"), std::string("prismlauncher"));
  CHECK_EQ(desktopExecProgram("/usr/bin/flatpak run --branch=stable com.valvesoftware.Steam @@u %U @@"),
           std::string("com.valvesoftware.steam"));
  CHECK_EQ(desktopExecProgram("\"/opt/Game/game\""), std::string("game"));

  shardtest::TempDir temp;
  const auto file = [&](const std::string& name) {
    const std::string path = fromPath((temp.path / toPath(name)).make_preferred());
    servicestest::writeFile(path, "");
    return path;
  };
  // An Unreal game: the running program has no icon of its own; the launcher
  // two folders up has.
  const std::string running = file("Rocket/RocketGame/Binaries/Win64/RocketGame-Win64-Shipping.exe");
  const std::string launcher = file("Rocket/Rocket Game.exe");
  file("Rocket/Engine/Extras/Redist/UEPrereqSetup_x64.exe");
  file("Rocket/CrashReportClient.exe");
  file("Rocket/EasyAntiCheat_Setup.exe");
  shard::contract::GameIconRequest request;
  request.id = "rocket";
  request.name = "Rocket Game";
  request.executables = {"RocketGame-Win64-Shipping.exe"};
  request.path = running;
  const auto found = gameIconCandidates(request);
  CHECK(found.size() == 2);
  CHECK(std::find(found.begin(), found.end(), launcher) != found.end());
  // Found through the install folder while it does not run.
  request.path.reset();
  request.installPaths = {fromPath(temp.path / "Rocket")};
  CHECK_EQ(gameIconCandidates(request).size(), size_t{2});
}

void testInstalledPrograms()
{
  shardtest::TempDir temp;
  const auto file = [&](const std::string& name) {
    const std::string path = fromPath((temp.path / toPath(name)).make_preferred());
    servicestest::writeFile(path, "");
    return path;
  };
  const auto folder = [&](const char* name) { return fromPath((temp.path / name).make_preferred()); };
  const std::string peak = file("PEAK/PEAK.exe");
  const std::string settings = file("Toolkit/ConfigApp/Toolkit Settings.exe");
  file("Toolkit/ConfigApp/Deeper/hidden.exe");
  file("One/launcher.exe");
  file("Two/launcher.exe");
  file("Two/Game.exe");
  const std::string wallpaper = file("Wallpaper/wallpaper64.exe");
  file("Wallpaper/distribution/wallpaper64.exe");
  file("Wallpaper/readme.txt");
  const InstalledPrograms programs(
      {folder("PEAK"), folder("Toolkit"), folder("One"), folder("Two"), folder("Wallpaper"), folder("Missing")});
  const auto found = programs.find("peak.exe");
  CHECK(found && found->path == peak && found->folder == folder("PEAK"));
  const auto tool = programs.find("TOOLKIT SETTINGS.EXE"); // one folder down
  CHECK(tool && tool->path == settings && tool->folder == folder("Toolkit"));
  CHECK(!programs.find("hidden.exe"));   // two folders down
  CHECK(!programs.find("launcher.exe")); // in two games: which one?
  CHECK(!programs.find("game.exe"));     // in one here, in many elsewhere
  const auto copies = programs.find("wallpaper64.exe");
  CHECK(copies && copies->path == wallpaper); // two copies in one game
  CHECK(!programs.find("readme.txt"));
}

#ifdef _WIN32
// A hidden window of this program with an icon of its own, as Minecraft sets
// one on the window of Java.
void testWindowIcon()
{
  const std::string self = platform::executablePath();
  WNDCLASSW type{};
  type.lpfnWndProc = DefWindowProcW;
  type.hInstance = GetModuleHandleW(nullptr);
  type.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  type.lpszClassName = L"ShardWindowIconTest";
  RegisterClassW(&type);
  const HWND window = CreateWindowExW(0, type.lpszClassName, L"Icon test", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr,
                                      nullptr, type.hInstance, nullptr);
  CHECK(window != nullptr);
  CHECK(!platform::windowIcon(self)); // the icon of its class is not its own

  BITMAPINFO info{};
  info.bmiHeader = {sizeof(BITMAPINFOHEADER), 32, -32, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
  void* bits = nullptr;
  const HBITMAP color = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  for (int i = 0; i < 32 * 32; ++i)
    reinterpret_cast<uint32_t*>(bits)[i] = 0xff408020; // ARGB
  const std::vector<uint8_t> opaque(32 * 4, 0);
  const HBITMAP mask = CreateBitmap(32, 32, 1, 1, opaque.data());
  ICONINFO parts{TRUE, 0, 0, mask, color};
  const HICON icon = CreateIconIndirect(&parts);
  SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
  const auto image = platform::windowIcon(self);
  CHECK(image && image->width == 32 && image->height == 32);
  CHECK(image && image->bgra[0] == 0x20 && image->bgra[1] == 0x80 && image->bgra[2] == 0x40 && image->bgra[3] == 0xff);
  CHECK(!platform::windowIcon(self + ".other.exe"));

  DestroyWindow(window);
  UnregisterClassW(type.lpszClassName, type.hInstance);
  DestroyIcon(icon);
  DeleteObject(color);
  DeleteObject(mask);
}
#endif

void testIconCache()
{
#ifdef _WIN32
  shardtest::TempDir temp;
  servicestest::writeFile(fromPath(temp.path / "game-icons" / "old.png"), "x");
  servicestest::TestLoop loop;
  IconService icons({fromPath(temp.path), loop.executor(), [](const std::string&) {}});
  IconService::Icons result;
  int answers = 0;
  const auto take = [&](const Result<IconService::Icons>& found) {
    result = found.value();
    ++answers;
  };
  wchar_t windows[MAX_PATH];
  GetWindowsDirectoryW(windows, MAX_PATH);
  std::filesystem::create_directories(temp.path / "Files");
  std::filesystem::copy_file(std::filesystem::path(windows) / "explorer.exe", temp.path / "Files" / "files.exe");
  shard::contract::GameIconRequest request;
  request.id = "files";
  request.name = "Files";
  request.executables = {"files.exe"};
  request.installPaths = {fromPath(temp.path / "Files")};
  shard::contract::GameIconRequest unknown;
  unknown.id = "unknown";
  unknown.name = "No such game";
  icons.games({request, unknown}, take);
  CHECK(loop.until([&] { return answers == 1; }));
  CHECK(result.size() == 1 && servicestest::fileExists(result["files"]));
  CHECK(!servicestest::fileExists(fromPath(temp.path / "game-icons")));
  // Stays after the game is gone.
  std::filesystem::remove_all(temp.path / "Files");
  IconService later({fromPath(temp.path), loop.executor(), [](const std::string&) {}});
  later.games({request}, take);
  CHECK(loop.until([&] { return answers == 2; }));
  CHECK_EQ(result.size(), size_t{1});
  icons.programs({"explorer.exe", "not running.exe", "../evil"}, take);
  CHECK(loop.until([&] { return answers == 3; }));
  CHECK(result.size() == 1 && result.contains("explorer.exe"));
  // A program without an icon has none; the system's stand-in is not used.
  CHECK(!platform::programIcon(servicestest::testExecutable()));
#endif
}

} // namespace

void servicestest::runDesktopTests()
{
  testNotifier();
  testSlowSaves();
  testElevatedWarning();
  testPopup();
  testAutostart();
  testSingleInstance();
  testEnvironment();
}

void servicestest::runIconTests()
{
  testIconCandidates();
  testInstalledPrograms();
  testIconCache();
#ifdef _WIN32
  testWindowIcon();
#endif
}
