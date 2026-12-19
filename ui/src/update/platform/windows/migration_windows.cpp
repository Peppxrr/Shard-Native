#include "migration_windows.h"

#include "run_program.h"
#include "text.h"
#include "update/install_location.h"

#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>

#include <stdexcept>
#include <thread>

namespace shard::update {

namespace fs = std::filesystem;

namespace {

std::string narrow(const std::wstring& text)
{
  if (text.empty())
    return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string result(static_cast<size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
  return result;
}

std::optional<std::wstring> readString(HKEY root, const std::wstring& key, const wchar_t* name)
{
  DWORD size = 0;
  const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
  if (RegGetValueW(root, key.c_str(), name, flags, nullptr, nullptr, &size) != ERROR_SUCCESS)
    return std::nullopt;
  std::wstring value(size / sizeof(wchar_t) + 1, L'\0');
  if (RegGetValueW(root, key.c_str(), name, flags, nullptr, value.data(), &size) != ERROR_SUCCESS)
    return std::nullopt;
  value.resize(wcsnlen(value.c_str(), value.size()));
  return value;
}

bool setString(HKEY root, const std::wstring& key, const std::wstring& name, const std::wstring& value)
{
  HKEY handle = nullptr;
  if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &handle, nullptr) != ERROR_SUCCESS)
    return false;
  const LSTATUS status = RegSetValueExW(handle, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                                        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(handle);
  return status == ERROR_SUCCESS;
}

fs::path knownFolder(const KNOWNFOLDERID& id)
{
  PWSTR path = nullptr;
  fs::path result;
  if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path)))
    result = path;
  CoTaskMemFree(path);
  return result;
}

// COM for the shell link object, on whatever thread the migration runs.
struct Com {
  bool owned;
  Com() : owned(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {}
  ~Com()
  {
    if (owned)
      CoUninitialize();
  }
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;
};

template <class T> struct Releaser {
  T* value = nullptr;
  ~Releaser()
  {
    if (value)
      value->Release();
  }
};

class WindowsMigrationSystem : public MigrationSystem {
public:
  explicit WindowsMigrationSystem(WindowsMigrationPlaces places) : places_(std::move(places))
  {
    if (places_.localAppData.empty())
      places_.localAppData = knownFolder(FOLDERID_LocalAppData);
    if (places_.userPrograms.empty())
      places_.userPrograms = knownFolder(FOLDERID_UserProgramFiles);
    if (places_.userPrograms.empty()) // it does not exist yet
      places_.userPrograms = places_.localAppData / L"Programs";
    if (places_.desktop.empty())
      places_.desktop = knownFolder(FOLDERID_Desktop);
    if (places_.startMenuPrograms.empty())
      places_.startMenuPrograms = knownFolder(FOLDERID_Programs);
    if (places_.taskbarPins.empty()) {
      const fs::path roaming = knownFolder(FOLDERID_RoamingAppData);
      if (!roaming.empty())
        places_.taskbarPins = roaming / L"Microsoft" / L"Internet Explorer" / L"Quick Launch" / L"User Pinned" / L"TaskBar";
    }
  }

  std::optional<ElectronUninstallEntry> uninstallEntry() override
  {
    const auto command = readString(places_.root, places_.uninstallKey, L"UninstallString");
    if (!command)
      return std::nullopt;
    const std::wstring location = readString(places_.root, places_.installKey, L"InstallLocation").value_or(L"");
    return ElectronUninstallEntry{narrow(*command),
                                  narrow(readString(places_.root, places_.uninstallKey, L"DisplayVersion").value_or(L"")),
                                  location.empty() ? places_.userPrograms / L"Shard" : fs::path(location)};
  }

  void removeUninstallEntry() override
  {
    RegDeleteTreeW(places_.root, places_.uninstallKey.c_str());
    RegDeleteKeyW(places_.root, places_.uninstallKey.c_str());
    RegDeleteTreeW(places_.root, places_.installKey.c_str());
    RegDeleteKeyW(places_.root, places_.installKey.c_str());
  }

  fs::path localAppData() override { return places_.localAppData; }
  fs::path tempFolder() override
  {
    std::error_code error;
    return places_.temp.empty() ? fs::temp_directory_path(error) : places_.temp;
  }

  bool samePath(const fs::path& a, const fs::path& b) override
  {
    const auto comparable = [](const fs::path& path) {
      std::wstring text = path.lexically_normal().make_preferred().wstring();
      while (text.ends_with(L'\\'))
        text.pop_back();
      return text;
    };
    const std::wstring left = comparable(a), right = comparable(b);
    return CompareStringOrdinal(left.c_str(), static_cast<int>(left.size()), right.c_str(), static_cast<int>(right.size()),
                                TRUE) == CSTR_EQUAL;
  }

  bool isInside(const fs::path& file, const fs::path& folder) override { return pathInside(file, folder); }

  std::vector<fs::path> processesInside(const fs::path& folder) override
  {
    std::vector<fs::path> found;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    if (snapshot == INVALID_HANDLE_VALUE || !Process32FirstW(snapshot, &entry)) {
      if (snapshot != INVALID_HANDLE_VALUE)
        CloseHandle(snapshot);
      throw std::runtime_error("Windows does not list the running programs");
    }
    for (BOOL more = TRUE; more; more = Process32NextW(snapshot, &entry)) {
      // Only asks for the image name; nothing here can change the process.
      const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
      if (!process)
        continue;
      wchar_t image[MAX_PATH * 4];
      DWORD size = static_cast<DWORD>(std::size(image));
      if (QueryFullProcessImageNameW(process, 0, image, &size) && pathInside(fs::path(std::wstring(image, size)), folder))
        found.emplace_back(std::wstring(image, size));
      CloseHandle(process);
    }
    CloseHandle(snapshot);
    return found;
  }

  std::unique_ptr<RunningProgram> start(const fs::path& program, const std::vector<std::string>& arguments) override
  {
    return startProgram(program, arguments);
  }

  int retargetLoginItems(const fs::path& folder, const fs::path& executable) override
  {
    const auto items = loginItemsInside(folder, places_.login);
    for (const LoginItem& item : items)
      setString(places_.login.root, places_.login.run, item.name, quoted(executable.wstring()));
    return static_cast<int>(items.size());
  }

  int removeLoginItems(const fs::path& folder) override
  {
    const auto items = loginItemsInside(folder, places_.login);
    for (const LoginItem& item : items)
      removeLoginItem(item.name, places_.login);
    return static_cast<int>(items.size());
  }

  void addLoginItem(const fs::path& executable) override
  {
    // The setting says on, so an old "switched off in Task Manager" mark of
    // the same name does not apply.
    removeLoginItem(places_.loginName, places_.login);
    setString(places_.login.root, places_.login.run, places_.loginName, quoted(executable.wstring()));
  }

  int removeVulkanLayers(const fs::path& folder) override
  {
    HKEY key = nullptr;
    if (RegOpenKeyExW(places_.root, places_.vulkanLayers.c_str(), 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS)
      return 0;
    std::vector<std::wstring> stale;
    wchar_t name[32768];
    for (DWORD index = 0;; ++index) {
      DWORD size = static_cast<DWORD>(std::size(name));
      const LSTATUS status = RegEnumValueW(key, index, name, &size, nullptr, nullptr, nullptr, nullptr);
      if (status == ERROR_NO_MORE_ITEMS)
        break;
      // The value name is the path of the layer's manifest.
      if (status == ERROR_SUCCESS && pathInside(fs::path(std::wstring(name, size)), folder))
        stale.emplace_back(name, size);
    }
    for (const std::wstring& value : stale)
      RegDeleteValueW(key, value.c_str());
    RegCloseKey(key);
    return static_cast<int>(stale.size());
  }

  std::vector<fs::path> shortcuts() override
  {
    std::vector<fs::path> links;
    for (const fs::path& folder : {places_.desktop, places_.startMenuPrograms, places_.taskbarPins}) {
      std::error_code error;
      if (!folder.empty() && fs::is_regular_file(folder / L"Shard.lnk", error))
        links.push_back(folder / L"Shard.lnk");
    }
    return links;
  }

  std::optional<fs::path> shortcutTarget(const fs::path& link) override
  {
    const Com com;
    Releaser<IShellLinkW> shell;
    Releaser<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell.value))) ||
        FAILED(shell.value->QueryInterface(IID_PPV_ARGS(&file.value))) || FAILED(file.value->Load(link.c_str(), STGM_READ)))
      return std::nullopt;
    wchar_t target[MAX_PATH * 4] = {};
    // Stored path only; Resolve() could go looking for a moved file.
    if (FAILED(shell.value->GetPath(target, static_cast<int>(std::size(target)), nullptr, 0)) || !target[0])
      return std::nullopt;
    return fs::path(target);
  }

  bool retargetShortcut(const fs::path& link, const fs::path& target) override
  {
    const Com com;
    Releaser<IShellLinkW> shell;
    Releaser<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell.value))) ||
        FAILED(shell.value->QueryInterface(IID_PPV_ARGS(&file.value))) ||
        FAILED(file.value->Load(link.c_str(), STGM_READWRITE)))
      return false;
    // Name, arguments and the AppUserModelID stay as the user's link had them.
    return SUCCEEDED(shell.value->SetPath(target.c_str())) &&
           SUCCEEDED(shell.value->SetWorkingDirectory(target.parent_path().c_str())) &&
           SUCCEEDED(shell.value->SetIconLocation(target.c_str(), 0)) && SUCCEEDED(file.value->Save(link.c_str(), TRUE));
  }

  void flush(const fs::path& file) override
  {
    const HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
      return;
    FlushFileBuffers(handle);
    CloseHandle(handle);
  }

  void sleep(std::chrono::milliseconds duration) override { std::this_thread::sleep_for(duration); }

private:
  WindowsMigrationPlaces places_;
};

} // namespace

std::shared_ptr<MigrationSystem> windowsMigrationSystem(WindowsMigrationPlaces places)
{
  return std::make_shared<WindowsMigrationSystem>(std::move(places));
}

std::unique_ptr<ElectronMigration> openElectronMigration(const fs::path& userData,
                                                         std::function<void(const std::string&, const std::string&)> log)
{
  const fs::path executable = currentExecutable();
  const auto location = locateInstallation(executable);
  if (!location || location->portable)
    return nullptr;
  MigrationOptions options;
  options.userData = userData;
  options.newExecutable = executable;
  options.system = windowsMigrationSystem();
  options.log = std::move(log);
  return std::make_unique<ElectronMigration>(std::move(options));
}

} // namespace shard::update
