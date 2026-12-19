#pragma once

// "Start with Windows" entries: values under ...\CurrentVersion\Run and the
// matching ...\Explorer\StartupApproved\Run values, which hold whether the
// user switched an entry off in Task Manager.

#include <windows.h>

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace shard::update {

struct LoginItemKeys {
  HKEY root = HKEY_CURRENT_USER;
  std::wstring run = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
  std::wstring approved = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
};

struct LoginItem {
  std::wstring name;
  std::wstring command;
  std::filesystem::path executable;
};

// Whether a file lies inside a folder, ignoring case as Windows does.
bool pathInside(const std::filesystem::path& file, const std::filesystem::path& folder);

// The program a Run command starts: the quoted first part, or everything up
// to the first ".exe" for an unquoted path with spaces.
std::filesystem::path commandExecutable(const std::wstring& command);

// Entries are found by the program they start, not by their name: the name
// depends on how the app that wrote them identified itself.
std::vector<LoginItem> loginItemsInside(const std::filesystem::path& folder, const LoginItemKeys& keys = {});
void removeLoginItem(const std::wstring& name, const LoginItemKeys& keys = {});

} // namespace shard::update
