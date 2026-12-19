#include "platform/autostart.h"

#include "platform/windows/win_util.h"

#include <stdexcept>

namespace shard::ui::platform {

namespace {

// The name the first versions of Shard used, so their entry is taken over
// instead of starting the app twice.
constexpr const wchar_t* kName = L"com.shard.app";

std::wstring key(const Autostart& entry, const wchar_t* name)
{
  return (entry.location.empty() ? std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion") : widen(entry.location)) +
         L"\\" + name;
}

// One argument as CommandLineToArgvW reads it back. Paths contain no quotes.
std::wstring commandLine(const Autostart& entry)
{
  std::wstring command = L"\"" + widen(entry.program) + L"\"";
  for (const auto& arg : entry.args)
    command += L" " + widen(arg);
  return command;
}

void check(LSTATUS status)
{
  if (status != ERROR_SUCCESS)
    throw std::runtime_error(windowsError(static_cast<DWORD>(status)));
}

} // namespace

void setAutostart(const Autostart& entry, bool enabled, bool byUser)
{
  const std::wstring run = key(entry, L"Run");
  if (!enabled) {
    const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, run.c_str(), kName);
    return check(status == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : status);
  }
  const std::wstring command = commandLine(entry);
  check(RegSetKeyValueW(HKEY_CURRENT_USER, run.c_str(), kName, REG_SZ, command.c_str(),
                        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t))));
  // Task Manager keeps its own on/off mark beside the entry.
  if (byUser)
    RegDeleteKeyValueW(HKEY_CURRENT_USER, key(entry, L"Explorer\\StartupApproved\\Run").c_str(), kName);
}

bool autostartEnabled(const Autostart& entry)
{
  wchar_t command[2048];
  DWORD bytes = sizeof(command);
  if (RegGetValueW(HKEY_CURRENT_USER, key(entry, L"Run").c_str(), kName, RRF_RT_REG_SZ, nullptr, command, &bytes) !=
          ERROR_SUCCESS ||
      commandLine(entry) != command)
    return false;
  BYTE mark[12] = {};
  bytes = sizeof(mark);
  // An odd first byte means switched off.
  return RegGetValueW(HKEY_CURRENT_USER, key(entry, L"Explorer\\StartupApproved\\Run").c_str(), kName, RRF_RT_REG_BINARY,
                      nullptr, mark, &bytes) != ERROR_SUCCESS ||
         (mark[0] & 1) == 0;
}

} // namespace shard::ui::platform
