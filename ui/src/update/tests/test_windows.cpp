// The Windows transport against a small HTTP server in this process, and the
// "start with Windows" entries in a registry key of their own.
#include <winsock2.h>
#include <ws2tcpip.h>

#include "fake_installation.h"
#include "update/install_location.h"
#include "update/platform/windows/http_client.h"
#include "update/platform/windows/installer_hooks_windows.h"
#include "update/platform/windows/login_items.h"
#include "update/platform/windows/migration_windows.h"
#include "update/platform/windows/run_program.h"
#include "update/platform/windows/text.h"

#include <shobjidl.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>

using namespace updatetest;
using namespace std::chrono_literals;
using namespace shard::update;
using shardtest::readFile;
using shardtest::TempDir;
namespace fs = std::filesystem;

namespace {

struct Answer {
  int status = 200;
  std::string body;
  std::string headers;
  size_t sendOnly = std::string::npos; // close the connection after this many bytes
  bool stall = false;                  // or keep it open without sending more
};

class Server {
public:
  Server()
  {
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
    listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof address);
    int size = sizeof address;
    getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size);
    port_ = ntohs(address.sin_port);
    listen(listener_, 8);
    thread_ = std::thread([this] { run(); });
  }
  ~Server()
  {
    stopping_ = true;
    closesocket(listener_);
    thread_.join();
    WSACleanup();
  }
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  std::string url(const std::string& path = "") const
  {
    return "http://127.0.0.1:" + std::to_string(port_) + "/" + path;
  }
  void set(const std::string& path, Answer answer)
  {
    std::lock_guard lock(mutex_);
    answers_["/" + path] = std::move(answer);
  }
  std::vector<std::string> requests()
  {
    std::lock_guard lock(mutex_);
    return std::exchange(requests_, {});
  }

private:
  void run()
  {
    for (;;) {
      const SOCKET client = accept(listener_, nullptr, nullptr);
      if (client == INVALID_SOCKET)
        return;
      serve(client);
      closesocket(client);
    }
  }

  void serve(SOCKET client)
  {
    std::string request;
    char buffer[2048];
    while (request.find("\r\n\r\n") == std::string::npos) {
      const int count = recv(client, buffer, sizeof buffer, 0);
      if (count <= 0)
        return;
      request.append(buffer, static_cast<size_t>(count));
    }
    const size_t start = request.find(' ') + 1;
    const std::string path = request.substr(start, request.find(' ', start) - start);
    Answer answer;
    answer.status = 404;
    answer.body = "missing";
    {
      std::lock_guard lock(mutex_);
      requests_.push_back(path);
      if (const auto it = answers_.find(path); it != answers_.end())
        answer = it->second;
    }
    const std::string head = "HTTP/1.1 " + std::to_string(answer.status) +
                             " X\r\nContent-Length: " + std::to_string(answer.body.size()) +
                             "\r\nConnection: close\r\n" + answer.headers + "\r\n";
    send(client, head.data(), static_cast<int>(head.size()), 0);
    const size_t count = std::min(answer.sendOnly, answer.body.size());
    size_t sent = 0;
    while (sent < count) {
      const int n = send(client, answer.body.data() + sent, static_cast<int>(count - sent), 0);
      if (n <= 0)
        return;
      sent += static_cast<size_t>(n);
    }
    while (answer.stall && !stopping_) {
      // Until the client gives up.
      fd_set set;
      FD_ZERO(&set);
      FD_SET(client, &set);
      timeval wait{0, 10000};
      if (select(0, &set, nullptr, nullptr, &wait) > 0)
        return;
    }
    shutdown(client, SD_SEND);
  }

  SOCKET listener_ = INVALID_SOCKET;
  unsigned short port_ = 0;
  std::atomic<bool> stopping_{false};
  std::thread thread_;
  std::mutex mutex_;
  std::map<std::string, Answer> answers_;
  std::vector<std::string> requests_;
};

int statusOf(const std::function<void()>& action)
{
  try {
    action();
  } catch (const HttpError& error) {
    return error.status();
  }
  return -1;
}

void httpClient()
{
  Server server;
  const TempDir dir("shard-update-");
  const fs::path file = dir.path / "file";
  HttpClient client("Shard test", {1000, 300});
  const std::string big(300000, 'b');
  server.set("a", {200, "hello", {}});
  server.set("moved", {302, "", "Location: " + server.url("a") + "\r\n"});
  server.set("big", {200, big, {}});
  server.set("cut", {200, big, {}, 100000});
  server.set("stalled", {200, big, {}, 100000, true});

  CHECK_EQ(client.get(server.url("a"), 100), std::string("hello"));
  CHECK_EQ(client.get(server.url("moved"), 100), std::string("hello"));
  CHECK_EQ(statusOf([&] { client.get(server.url("none"), 100); }), 404);
  CHECK_EQ(statusOf([&] { client.get(server.url("a"), 4); }), 0); // larger than allowed
  CHECK_EQ(statusOf([&] { client.get("http://127.0.0.1:1/", 4); }), 0);
  CHECK_EQ(statusOf([&] { client.get("no address", 4); }), 0);

  uint64_t last = 0;
  client.download(server.url("big"), file, big.size(), [&](uint64_t bytes) {
    CHECK(bytes > last);
    last = bytes;
  });
  CHECK_EQ(last, uint64_t(big.size()));
  CHECK(readFile(file) == big);
  const auto fails = [&](const char* path, uint64_t size) {
    const int status = statusOf([&] { client.download(server.url(path), file, size, {}); });
    CHECK(!fs::exists(file));
    return status;
  };
  CHECK_EQ(fails("cut", big.size()), 0);
  CHECK_EQ(fails("big", big.size() + 1), 0);
  CHECK_EQ(fails("big", big.size() - 1), 0);
  CHECK_EQ(fails("none", 7), 404);
  auto begin = std::chrono::steady_clock::now();
  CHECK_EQ(fails("stalled", big.size()), 0);
  CHECK(std::chrono::steady_clock::now() - begin < 5s);

  HttpClient patient("Shard test");
  std::thread stopper([&] {
    std::this_thread::sleep_for(100ms);
    patient.cancel();
  });
  begin = std::chrono::steady_clock::now();
  CHECK_EQ(statusOf([&] { patient.download(server.url("stalled"), file, big.size(), {}); }), 0);
  CHECK(std::chrono::steady_clock::now() - begin < 5s);
  stopper.join();
  CHECK_EQ(statusOf([&] { patient.get(server.url("a"), 100); }), 0); // stays cancelled
}

// The same addresses as on GitHub: the feed under "latest", every package
// under the tag of its version.
void releaseLayout()
{
  Server server;
  FakeInstallation app;
  UpdateFeed feed;
  feed.feedBase = server.url("latest/download/");
  feed.packageBase = server.url("download/v{version}/");
  const auto backend = app.open(feed);

  const auto codeOfCheck = [&] {
    try {
      backend->checkForUpdates();
    } catch (const UpdateError& error) {
      return error.code();
    }
    return UpdateError::Code::PackageDamaged;
  };
  CHECK(codeOfCheck() == UpdateError::Code::FeedMissing);
  server.set("latest/download/releases.win.json", {503, "busy", {}});
  CHECK(codeOfCheck() == UpdateError::Code::General);

  const std::string bytes = packageBytes("0.2.1") + std::string(200000, '\0');
  const std::string path = "download/v0.2.1/ShardUnitTest-0.2.1-full.nupkg";
  server.set("latest/download/releases.win.json", {200, feedText({feedEntry("0.2.1", bytes)}), {}});
  server.requests();
  CHECK(backend->checkForUpdates().has_value());
  CHECK(server.requests() == std::vector<std::string>{"/latest/download/releases.win.json"});

  bool full = false;
  std::vector<shard::contract::UpdateProgress> progress;
  const DownloadObserver observer{[&](const auto& p) { progress.push_back(p); }, [&] { full = true; }};
  server.set(path, {200, bytes, {}, bytes.size() / 2}); // interrupted
  CHECK_THROWS(backend->downloadUpdate(observer));
  CHECK(!fs::exists(app.location.packages / "ShardUnitTest-0.2.1-full.partial"));
  CHECK(!backend->verifyDownloaded("0.2.1"));

  server.set(path, {200, bytes, {}});
  server.requests();
  progress.clear();
  backend->downloadUpdate(observer);
  CHECK(server.requests() == std::vector<std::string>{"/" + path});
  CHECK(full);
  CHECK(!progress.empty() && progress.back().percent == 100.0);
  CHECK(!progress.empty() && progress.back().total == static_cast<double>(bytes.size()));
  CHECK(backend->verifyDownloaded("0.2.1"));

  // Closing Shard during the download.
  server.set("latest/download/releases.win.json", {200, feedText({feedEntry("0.2.2", bytes)}), {}});
  server.set("download/v0.2.2/ShardUnitTest-0.2.2-full.nupkg", {200, bytes, {}, 1000, true});
  CHECK(backend->checkForUpdates().has_value());
  std::thread stopper([&] {
    std::this_thread::sleep_for(150ms);
    backend->cancel();
  });
  const auto begin = std::chrono::steady_clock::now();
  CHECK_THROWS(backend->downloadUpdate({}));
  CHECK(std::chrono::steady_clock::now() - begin < 5s);
  stopper.join();
}

// Only this key is written. The real Run key is never opened.
void loginItems()
{
  CHECK(commandExecutable(L"\"C:\\A B\\x.exe\" --hidden") == fs::path(L"C:\\A B\\x.exe"));
  CHECK(commandExecutable(L"  C:\\A B\\x.EXE --hidden") == fs::path(L"C:\\A B\\x.EXE"));
  CHECK(commandExecutable(L"tool -x") == fs::path(L"tool"));
  CHECK(commandExecutable(L"\"unfinished").empty());
  CHECK(commandExecutable(L"").empty());

  const std::wstring base = L"Software\\ShardUnitTest-" + std::to_wstring(GetCurrentProcessId());
  struct Cleanup {
    std::wstring key;
    ~Cleanup() { RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str()); }
  } cleanup{base};
  const LoginItemKeys keys{HKEY_CURRENT_USER, base + L"\\Run", base + L"\\Approved"};
  const auto set = [&](const std::wstring& path, const wchar_t* name, const std::wstring& value) {
    RegSetKeyValueW(HKEY_CURRENT_USER, path.c_str(), name, REG_SZ, value.c_str(),
                    static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
  };
  set(keys.run, L"com.shard.app", L"\"C:\\Users\\x\\Shard\\current\\shard.exe\" --hidden");
  set(keys.run, L"Upper", L"c:/users/X/SHARD/Current/shard.exe");
  set(keys.run, L"Neighbour", L"\"C:\\Users\\x\\Shard Tools\\shard.exe\"");
  set(keys.run, L"Trick", L"\"C:\\Users\\x\\Shard\\..\\Other\\shard.exe\"");
  set(keys.run, L"Other", L"notepad");
  set(keys.approved, L"com.shard.app", L"x");
  auto items = loginItemsInside(L"C:\\Users\\x\\Shard\\", keys);
  std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
  CHECK_EQ(items.size(), size_t(2));
  CHECK(items.size() == 2 && items[0].name == L"Upper" && items[1].name == L"com.shard.app");
  for (const auto& item : items)
    removeLoginItem(item.name, keys);
  CHECK(loginItemsInside(L"C:\\Users\\x\\Shard", keys).empty());
  CHECK_EQ(loginItemsInside(L"C:\\", keys).size(), size_t(2));
  CHECK(RegGetValueW(HKEY_CURRENT_USER, keys.approved.c_str(), L"com.shard.app", RRF_RT_ANY, nullptr, nullptr,
                     nullptr) == ERROR_FILE_NOT_FOUND);
}

// The Windows side of the move from the Electron app, in registry keys and
// folders of this test. Nothing here reads the real places.
void migrationSystem()
{
  TempDir dir("shard-migration-windows-");
  const std::wstring base = L"Software\\ShardUnitTest-Migration-" + std::to_wstring(GetCurrentProcessId());
  struct Cleanup {
    std::wstring key;
    ~Cleanup() { RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str()); }
  } cleanup{base};
  WindowsMigrationPlaces places;
  places.uninstallKey = base + L"\\Uninstall";
  places.installKey = base + L"\\Install";
  places.login = {HKEY_CURRENT_USER, base + L"\\Run", base + L"\\Approved"};
  places.vulkanLayers = base + L"\\Layers";
  places.localAppData = dir.path / "Local";
  places.temp = dir.path / "Temp";
  places.userPrograms = dir.path / "User Programs";
  places.desktop = dir.path / "Desktop";
  places.startMenuPrograms = dir.path / "Programs";
  places.taskbarPins = dir.path / "Pins";
  const fs::path old = places.localAppData / "Programs" / "Shard";
  const fs::path fresh = places.localAppData / "Shard" / "current" / "shard.exe";
  for (const fs::path& folder : {old, fresh.parent_path(), places.desktop, places.startMenuPrograms, places.taskbarPins})
    fs::create_directories(folder);
  shardtest::writeFile(old / "Shard.exe", "x");
  shardtest::writeFile(fresh, "x");
  const auto set = [&](const std::wstring& path, const std::wstring& name, const std::wstring& value) {
    RegSetKeyValueW(HKEY_CURRENT_USER, path.c_str(), name.c_str(), REG_SZ, value.c_str(),
                    static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
  };
  const auto get = [&](const std::wstring& path, const std::wstring& name) {
    wchar_t text[1024];
    DWORD size = sizeof text;
    return RegGetValueW(HKEY_CURRENT_USER, path.c_str(), name.c_str(), RRF_RT_REG_SZ, nullptr, text, &size) == ERROR_SUCCESS
               ? std::wstring(text)
               : std::wstring(L"<none>");
  };
  const auto system = windowsMigrationSystem(places);

  CHECK(!system->uninstallEntry());
  set(places.uninstallKey, L"UninstallString", L"\"C:\\J\u00f6rg\\Uninstall Shard.exe\" /currentuser");
  set(places.uninstallKey, L"DisplayVersion", L"0.1.15");
  // Without a location the uninstaller works in the user's program folder.
  CHECK(system->uninstallEntry() && system->uninstallEntry()->installLocation == places.userPrograms / "Shard");
  set(places.installKey, L"InstallLocation", L"C:\\x");
  const auto entry = system->uninstallEntry();
  CHECK(entry && entry->displayVersion == "0.1.15" && entry->uninstallString.find("J\xc3\xb6rg") != std::string::npos);
  CHECK(entry && entry->installLocation == L"C:\\x");
  system->removeUninstallEntry();
  CHECK(!system->uninstallEntry());
  CHECK(get(places.installKey, L"InstallLocation") == L"<none>");

  CHECK(system->samePath(L"C:/A/Uninstall SHARD.exe", L"c:\\a\\x\\..\\Uninstall Shard.exe"));
  CHECK(!system->samePath(L"C:\\A\\Uninstall Shard.exe", L"C:\\AB\\Uninstall Shard.exe"));
  CHECK(system->samePath(L"C:\\A\\Shard\\", L"C:\\a\\shard"));
  CHECK(!system->samePath(L"C:\\A\\Shard", L"C:\\A"));

  const std::wstring oldCommand = L"\"" + (old / "Shard.exe").wstring() + L"\"", newCommand = L"\"" + fresh.wstring() + L"\"";
  set(places.login.run, L"com.shard.app", oldCommand);
  set(places.login.run, L"Other", L"notepad");
  set(places.login.approved, L"com.shard.app", L"switched off");
  CHECK_EQ(system->retargetLoginItems(old, fresh), 1);
  CHECK(get(places.login.run, L"com.shard.app") == newCommand);
  CHECK(get(places.login.approved, L"com.shard.app") == L"switched off");
  CHECK_EQ(system->retargetLoginItems(old, fresh), 0);
  system->addLoginItem(fresh);
  CHECK(get(places.login.run, L"com.shard.app") == newCommand);
  CHECK(get(places.login.approved, L"com.shard.app") == L"<none>");
  set(places.login.run, L"com.shard.app", oldCommand);
  CHECK_EQ(system->removeLoginItems(old), 1);
  CHECK(get(places.login.run, L"com.shard.app") == L"<none>");
  CHECK(get(places.login.run, L"Other") == L"notepad");

  // The uninstall hook: the installed core unregisters its Vulkan layer, and
  // entries that start the installed app go.
  InstallLocation location;
  location.root = fresh.parent_path().parent_path();
  location.binaries = fresh.parent_path();
  set(places.login.run, L"com.shard.app", newCommand + L" --minimized");
  std::vector<std::string> ran;
  removeRegistrations(location, places.login,
                      [&](const fs::path& program, const std::vector<std::string>& arguments, std::chrono::milliseconds) {
                        CHECK(program == location.binaries / "shardcore.exe");
                        ran = arguments;
                        return std::optional<int>(0);
                      });
  CHECK(ran == std::vector<std::string>{"--unregister-vulkan-layer"});
  CHECK(get(places.login.run, L"com.shard.app") == L"<none>");
  CHECK(get(places.login.run, L"Other") == L"notepad");

  // "Uninstall" in Settings starts Shard, which asks what to keep.
  const std::wstring listed = places.login.run + L"-uninstall";
  const std::wstring theirs = quoted((location.root / "Update.exe").wstring()) + L" --uninstall";
  CHECK(!offerUninstallChoices(location, listed)); // not in the list
  set(listed, L"UninstallString", theirs);
  set(listed, L"QuietUninstallString", theirs + L" --silent");
  set(listed, L"InstallLocation", dir.path.wstring()); // another copy
  CHECK(!offerUninstallChoices(location, listed));
  CHECK(get(listed, L"UninstallString") == theirs);
  set(listed, L"InstallLocation", location.root.wstring());
  for (int start = 0; start < 2; ++start) {
    CHECK(offerUninstallChoices(location, listed));
    CHECK(get(listed, L"UninstallString") == quoted((location.binaries / "shard.exe").wstring()) + L" --uninstall");
  }
  CHECK(get(listed, L"QuietUninstallString") == theirs + L" --silent");
  RegDeleteTreeW(HKEY_CURRENT_USER, listed.c_str());
  RegDeleteKeyW(HKEY_CURRENT_USER, listed.c_str());

  CHECK_EQ(system->removeVulkanLayers(old), 0);
  const std::wstring inside = (old / "resources" / "shard-vulkan64.json").wstring(), outside = L"C:\\Tools\\layer.json";
  const DWORD zero = 0;
  for (const std::wstring& name : {inside, outside})
    RegSetKeyValueW(HKEY_CURRENT_USER, places.vulkanLayers.c_str(), name.c_str(), REG_DWORD, &zero, sizeof zero);
  CHECK_EQ(system->removeVulkanLayers(old), 1);
  CHECK(RegGetValueW(HKEY_CURRENT_USER, places.vulkanLayers.c_str(), outside.c_str(), RRF_RT_ANY, nullptr, nullptr, nullptr) ==
        ERROR_SUCCESS);

  CHECK(system->shortcuts().empty());
  const fs::path link = places.desktop / "Shard.lnk";
  const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
  {
    IShellLinkW* shell = nullptr;
    IPersistFile* file = nullptr;
    CHECK(SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell))));
    shell->SetPath((old / "Shard.exe").c_str());
    shell->SetDescription(L"kept");
    shell->QueryInterface(IID_PPV_ARGS(&file));
    CHECK(SUCCEEDED(file->Save(link.c_str(), TRUE)));
    file->Release();
    shell->Release();
  }
  if (com)
    CoUninitialize();
  CHECK(system->shortcuts() == std::vector<fs::path>{link});
  const auto before = system->shortcutTarget(link);
  CHECK(before && system->isInside(*before, old));
  // The same folder under its short name, where the drive has those.
  wchar_t shortName[MAX_PATH];
  if (const DWORD length = GetShortPathNameW(old.c_str(), shortName, MAX_PATH); length > 0 && length < MAX_PATH) {
    const fs::path other(shortName);
    CHECK(system->isInside(*before, other) && system->isInside(other / "gone" / "Shard.exe", old));
    CHECK(!system->isInside(old, other) && !system->isInside(fresh, other));
  }
  fs::remove_all(old); // as after the uninstallation
  CHECK(system->retargetShortcut(link, fresh));
  const auto after = system->shortcutTarget(link);
  CHECK(after && after->filename() == L"shard.exe" && !system->isInside(*after, old));
  CHECK(!system->retargetShortcut(places.desktop / "None.lnk", fresh));

  CHECK(system->processesInside(dir.path).empty());
  CHECK(!system->processesInside(currentExecutable().parent_path()).empty()); // this test

  CHECK(programCommandLine(L"C:\\T p\\u.exe", {"/S", "a b", "_?=C:\\A B\\Shard"}) ==
        L"\"C:\\T p\\u.exe\" /S \"a b\" _?=C:\\A B\\Shard");
  wchar_t windows[MAX_PATH];
  GetSystemDirectoryW(windows, MAX_PATH);
  CHECK(runProgram(fs::path(windows) / "cmd.exe", {"/d", "/c", "exit", "3"}, 30s) == std::optional<int>(3));
  CHECK(!runProgram(dir.path / "missing.exe", {}, 1s));
  CHECK(!system->start(dir.path / "missing.exe", {}));
  // A program that takes longer than the first wait.
  const auto slow = system->start(fs::path(windows) / "ping.exe", {"-n", "2", "127.0.0.1"});
  CHECK(slow && !slow->wait(0ms));
  CHECK(slow && slow->wait(30s) == std::optional<int>(0));
  CHECK(slow && slow->wait(0ms) == std::optional<int>(0));

  // A build that was not installed must never look for the real old app.
  CHECK(openElectronMigration(dir.path, {}) == nullptr);
}

// What has to be true of an installation before it is updated.
void installationFolder()
{
  TempDir dir("shard-update-");
  InstallLocation location;
  location.root = dir.path / "app";
  location.binaries = location.root / "current";
  const fs::path hook = location.binaries / "obs-hook" / "graphics-hook64.dll";
  fs::create_directories(hook.parent_path());
  wchar_t text[MAX_PATH];
  GetSystemDirectoryW(text, MAX_PATH);
  const fs::path system = text;

  CHECK(canUpdate(location));
  CHECK_EQ(std::distance(fs::directory_iterator(location.root), fs::directory_iterator()), 1); // nothing is left
  const auto icacls = [&](const std::string& change, const std::string& who) {
    return runProgram(system / "icacls.exe", {location.root.string(), change, who}, 30s) == std::optional<int>(0);
  };
  CHECK(icacls("/deny", "*S-1-1-0:(WD)")); // nobody may add files, as in "Program Files"
  CHECK(!canUpdate(location));
  CHECK(icacls("/remove:d", "*S-1-1-0"));
  CHECK(canUpdate(location));

  CHECK(!hookInUse(location)); // no such file
  fs::copy_file(system / "version.dll", hook); // any DLL
  const auto time = fs::last_write_time(hook);
  CHECK(!hookInUse(location));
  const HMODULE loaded = LoadLibraryExW(hook.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
  CHECK(loaded != nullptr);
  CHECK(hookInUse(location));
  FreeLibrary(loaded);
  CHECK(!hookInUse(location));
  CHECK(fs::last_write_time(hook) == time);
}

} // namespace

void updatetest::runWindowsTests()
{
  httpClient();
  releaseLayout();
  loginItems();
  migrationSystem();
  installationFolder();
}
