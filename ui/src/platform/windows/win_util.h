// Shared by the Windows implementations in this folder.
#pragma once

#include <windows.h>

#include <string>
#include <string_view>
#include <utility>

namespace shard::ui::platform {

inline std::wstring widen(std::string_view text)
{
  if (text.empty())
    return {};
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length);
  return out;
}

inline std::string narrow(std::wstring_view text)
{
  if (text.empty())
    return {};
  const int length =
      WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<size_t>(length), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length, nullptr, nullptr);
  return out;
}

// System message for a Win32 error or HRESULT, without the trailing newline.
std::string windowsError(DWORD code);

class Handle {
public:
  Handle() = default;
  explicit Handle(HANDLE handle) : handle_(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
  Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  Handle& operator=(Handle&& other) noexcept
  {
    if (this != &other) {
      reset();
      handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
  }
  ~Handle() { reset(); }
  void reset()
  {
    if (handle_)
      CloseHandle(std::exchange(handle_, nullptr));
  }
  HANDLE get() const { return handle_; }
  const HANDLE* address() const { return &handle_; }
  explicit operator bool() const { return handle_ != nullptr; }

private:
  HANDLE handle_ = nullptr;
};

} // namespace shard::ui::platform
