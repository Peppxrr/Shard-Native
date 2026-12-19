// Derived from Shard's former patch to OBS Studio's
// plugins/win-capture/plugin-main.c, GPL-2.0-or-later, Copyright (C) Lain
// Bailey and the OBS Studio contributors.
#include "capture/windows/hook/vulkan_layer.h"

#include "capture/windows/hook/hook_payload.h"

#include <array>
#include <memory>
#include <string_view>
#include <system_error>
#include <vector>

namespace shard::hook {

namespace {

namespace fs = std::filesystem;

// HKEY_CURRENT_USER\SOFTWARE is one key for 32-bit and 64-bit programs, so both
// manifests are registered side by side; the loader skips the other one by its
// library_arch.
constexpr wchar_t kImplicitLayers[] = L"SOFTWARE\\Khronos\\Vulkan\\ImplicitLayers";
constexpr std::array<std::wstring_view, 2> kManifests = {L"shard-vulkan64.json", L"shard-vulkan32.json"};

struct KeyCloser {
  void operator()(HKEY key) const { RegCloseKey(key); }
};
using UniqueKey = std::unique_ptr<std::remove_pointer_t<HKEY>, KeyCloser>;

UniqueKey openKey(HKEY root, REGSAM access)
{
  HKEY key = nullptr;
  return RegOpenKeyExW(root, kImplicitLayers, 0, access, &key) == ERROR_SUCCESS ? UniqueKey(key) : UniqueKey();
}

// The value's name is the manifest's path; 0 means enabled.
fs::path manifestPath(const fs::path& directory, std::wstring_view name)
{
  fs::path path = directory / name;
  return path.make_preferred();
}

bool isShardManifest(const fs::path& path)
{
  const std::wstring name = path.filename().native();
  for (const std::wstring_view manifest : kManifests)
    if (_wcsicmp(name.c_str(), manifest.data()) == 0)
      return true;
  return false;
}

} // namespace

bool registerVulkanLayer(const fs::path& payloadDirectory, std::string& error, HKEY root)
{
  // The loader will map the DLL into every Vulkan program of this user.
  const auto payload = HookPayload::open(payloadDirectory, error);
  if (!payload) {
    // An earlier registration would keep loading the rejected files.
    unregisterVulkanLayer(payloadDirectory, root);
    return false;
  }
  for (const std::wstring_view name : kManifests) {
    std::error_code ec;
    if (!fs::is_regular_file(manifestPath(payloadDirectory, name), ec)) {
      error = "missing " + fs::path(name).string();
      unregisterVulkanLayer(payloadDirectory, root);
      return false;
    }
  }

  HKEY rawKey = nullptr;
  LSTATUS status = RegCreateKeyExW(root, kImplicitLayers, 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr,
                                   &rawKey, nullptr);
  if (status != ERROR_SUCCESS) {
    error = "cannot open the Vulkan layer key (" + std::to_string(status) + ")";
    return false;
  }
  const UniqueKey key(rawKey);

  std::vector<std::wstring> stale;
  std::vector<wchar_t> name(32768);
  for (DWORD index = 0;; ++index) {
    DWORD length = static_cast<DWORD>(name.size());
    if (RegEnumValueW(key.get(), index, name.data(), &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
      break;
    const fs::path path(std::wstring(name.data(), length));
    if (isShardManifest(path) && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
        (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND))
      stale.push_back(path.native());
  }
  for (const std::wstring& value : stale)
    RegDeleteValueW(key.get(), value.c_str());

  for (const std::wstring_view manifest : kManifests) {
    const DWORD enabled = 0;
    status = RegSetValueExW(key.get(), manifestPath(payloadDirectory, manifest).c_str(), 0, REG_DWORD,
                            reinterpret_cast<const BYTE*>(&enabled), sizeof(enabled));
    if (status != ERROR_SUCCESS) {
      error = "cannot register the Vulkan layer (" + std::to_string(status) + ")";
      unregisterVulkanLayer(payloadDirectory, root);
      return false;
    }
  }
  return true;
}

void unregisterVulkanLayer(const fs::path& payloadDirectory, HKEY root)
{
  if (const UniqueKey key = openKey(root, KEY_SET_VALUE))
    for (const std::wstring_view manifest : kManifests)
      RegDeleteValueW(key.get(), manifestPath(payloadDirectory, manifest).c_str());
}

bool vulkanLayerRegistered(const fs::path& payloadDirectory, HKEY root)
{
  const UniqueKey key = openKey(root, KEY_QUERY_VALUE);
  if (!key)
    return false;
  for (const std::wstring_view manifest : kManifests) {
    DWORD value = 1, size = sizeof(value);
    if (RegGetValueW(key.get(), nullptr, manifestPath(payloadDirectory, manifest).c_str(), RRF_RT_REG_DWORD, nullptr,
                     &value, &size) != ERROR_SUCCESS ||
        value != 0)
      return false;
  }
  return true;
}

} // namespace shard::hook
