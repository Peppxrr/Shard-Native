#include "installer_hooks_windows.h"

#include "text.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace shard::update {

std::filesystem::path installerLogFile(const std::string& appId)
{
  PWSTR folder = nullptr;
  std::filesystem::path path;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &folder)))
    path = std::filesystem::path(folder) / L"velopack" / ("velopack_" + appId + ".log");
  CoTaskMemFree(folder);
  return path;
}

bool startedForHook()
{
  int count = 0;
  wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &count);
  const bool hook = arguments && count > 1 && std::wstring(arguments[1]).starts_with(L"--veloapp-");
  LocalFree(arguments);
  return hook;
}

void setApplicationId()
{
  SetCurrentProcessExplicitAppUserModelID(L"com.shard.app"); // --aumid in scripts/package.ps1
}

void removeRegistrations(const InstallLocation& location, const LoginItemKeys& keys, const ProgramRunner& run)
{
  // The core knows which Vulkan layers are Shard's. It is still there: the
  // installer deletes the files after this hook. Games load a registered
  // layer, so an entry must not stay behind.
  run(location.binaries / "shardcore.exe", {"--unregister-vulkan-layer"}, std::chrono::seconds(15));
  for (const LoginItem& item : loginItemsInside(location.root, keys))
    removeLoginItem(item.name, keys);
}

void removeRegistrations(const InstallLocation& location)
{
  removeRegistrations(location, {}, runProgram);
}

bool offerUninstallChoices(const InstallLocation& location, const std::wstring& key)
{
  const auto read = [&](const wchar_t* name) {
    std::wstring text(32768, L'\0');
    DWORD bytes = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, text.data(), &bytes) != ERROR_SUCCESS)
      return std::wstring();
    text.resize(bytes / sizeof(wchar_t) - 1);
    return text;
  };
  const std::wstring folder = read(L"InstallLocation");
  std::error_code error;
  if (folder.empty() || !std::filesystem::equivalent(folder, location.root, error))
    return false;
  // QuietUninstallString stays the installer's: without a question, everything
  // of the user's is kept.
  const std::wstring command = quoted((location.binaries / L"shard.exe").wstring()) + L" --uninstall";
  return read(L"UninstallString") == command ||
         RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), L"UninstallString", REG_SZ, command.c_str(),
                         static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

void offerUninstallChoices()
{
  const auto location = locateInstallation(currentExecutable());
  if (location && !location->portable) // the key is named after --packId in scripts/package.ps1
    offerUninstallChoices(*location, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Shard");
}

bool startUninstaller(const InstallLocation& location)
{
  return startProgram(location.updater, {"--uninstall", "--silent"}) != nullptr;
}

} // namespace shard::update
