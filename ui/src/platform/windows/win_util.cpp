#include "platform/windows/win_util.h"

#include "platform/threads.h"

namespace shard::ui::platform {

std::string windowsError(DWORD code)
{
  wchar_t* text = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
      reinterpret_cast<wchar_t*>(&text), 0, nullptr);
  std::string message = length ? narrow({text, length}) : "Windows error " + std::to_string(code);
  LocalFree(text);
  while (!message.empty() && (message.back() == '\n' || message.back() == '\r' || message.back() == ' '))
    message.pop_back();
  return message;
}

void setThreadName(const std::string& name)
{
  SetThreadDescription(GetCurrentThread(), widen(name).c_str());
}

uint32_t currentProcessId()
{
  return GetCurrentProcessId();
}

} // namespace shard::ui::platform
