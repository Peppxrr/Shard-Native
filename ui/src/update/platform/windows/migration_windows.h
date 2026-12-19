#pragma once

// Where the Electron app left its traces on Windows. Every place can be
// replaced so that tests work on their own registry keys and folders.

#include "login_items.h"
#include "update/electron_migration.h"

#include <windows.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace shard::update {

struct WindowsMigrationPlaces {
  HKEY root = HKEY_CURRENT_USER;
  // electron-builder names both keys after the UUID v5 of the appId
  // com.shard.app.
  std::wstring uninstallKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\9adfc6b7-0b3a-5c6b-a88c-04ab51ca7ab6";
  std::wstring installKey = L"Software\\9adfc6b7-0b3a-5c6b-a88c-04ab51ca7ab6";
  LoginItemKeys login;
  // Electron names its Run value after the AppUserModelID, which
  // electron-builder sets to the appId. A new entry gets the same name, so
  // one written by either app is found by the other.
  std::wstring loginName = L"com.shard.app";
  std::wstring vulkanLayers = L"Software\\Khronos\\Vulkan\\ImplicitLayers";
  // Empty: the user's own folders. userPrograms is where the old uninstaller
  // looks for the app when InstallLocation is missing.
  std::filesystem::path localAppData, temp, userPrograms, desktop, startMenuPrograms, taskbarPins;
};

std::shared_ptr<MigrationSystem> windowsMigrationSystem(WindowsMigrationPlaces places = {});

} // namespace shard::update
