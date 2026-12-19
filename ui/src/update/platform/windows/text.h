#pragma once

#include <windows.h>

#include <string>

namespace shard::update {

// UTF-8 to UTF-16.
inline std::wstring wide(const std::string& text)
{
  if (text.empty())
    return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring result(static_cast<size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
  return result;
}

// A path for a command line. Paths cannot contain quotes.
inline std::wstring quoted(const std::wstring& text)
{
  return L"\"" + text + L"\"";
}

} // namespace shard::update
