#include "../../install_location.h"

#include <windows.h>

#include <string>
#include <system_error>

namespace shard::update {

namespace fs = std::filesystem;

fs::path currentExecutable()
{
  std::wstring path(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0)
      return {};
    if (length < path.size()) {
      path.resize(length);
      return path;
    }
    path.resize(path.size() * 2);
  }
}

// <root>\Update.exe, <root>\packages and <root>\current\<the application>.
std::optional<InstallLocation> locateInstallation(const fs::path& executable)
{
  const fs::path binaries = executable.parent_path();
  if (_wcsicmp(binaries.filename().c_str(), L"current") != 0)
    return std::nullopt;
  InstallLocation location;
  location.root = binaries.parent_path();
  location.updater = location.root / L"Update.exe";
  location.packages = location.root / L"packages";
  location.manifest = binaries / L"sq.version";
  location.binaries = binaries;
  std::error_code error;
  if (!fs::is_regular_file(location.updater, error) || !fs::is_regular_file(location.manifest, error))
    return std::nullopt;
  location.portable = fs::exists(location.root / L".portable", error);
  return location;
}

bool canUpdate(const InstallLocation& location)
{
  // The same question the library asks, so that both get the same answer.
  const fs::path file = location.root / (L".shard-write-test-" + std::to_wstring(GetCurrentProcessId()));
  const HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (handle == INVALID_HANDLE_VALUE)
    return false;
  CloseHandle(handle);
  return true;
}

bool hookInUse(const InstallLocation& location)
{
  // Games load these two, for the hook and as the Vulkan layer. A loaded file
  // cannot be opened for writing. Nothing is written, and no game is touched.
  for (const wchar_t* name : {L"graphics-hook64.dll", L"graphics-hook32.dll"}) {
    const HANDLE handle = CreateFileW((location.binaries / L"obs-hook" / name).c_str(), GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
                                      nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
      CloseHandle(handle);
      continue;
    }
    const DWORD error = GetLastError();
    if (error == ERROR_SHARING_VIOLATION || error == ERROR_USER_MAPPED_FILE || error == ERROR_LOCK_VIOLATION)
      return true;
  }
  return false;
}

} // namespace shard::update
