#include "login_items.h"

#include <algorithm>
#include <cwctype>

namespace shard::update {

namespace fs = std::filesystem;

namespace {

struct Key {
  HKEY value = nullptr;
  Key(HKEY root, const std::wstring& path, REGSAM access)
  {
    if (RegOpenKeyExW(root, path.c_str(), 0, access, &value) != ERROR_SUCCESS)
      value = nullptr;
  }
  ~Key()
  {
    if (value)
      RegCloseKey(value);
  }
  Key(const Key&) = delete;
  Key& operator=(const Key&) = delete;
};

std::wstring lower(std::wstring text)
{
  std::transform(text.begin(), text.end(), text.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  return text;
}

// A folder can have a second, short name such as "C:\Users\LONGNA~1", and
// programs pass on either of them. Only what exists has a long name to ask for,
// so the part that is gone is kept as it is.
std::wstring comparable(const fs::path& path)
{
  std::wstring text = path.lexically_normal().make_preferred().wstring();
  while (!text.empty() && text.back() == L'\\')
    text.pop_back();
  if (text.find(L'~') == std::wstring::npos)
    return lower(text);
  for (size_t end = text.size(); end != std::wstring::npos && end > 0; end = text.rfind(L'\\', end - 1)) {
    const std::wstring known = text.substr(0, end);
    std::wstring full(GetLongPathNameW(known.c_str(), nullptr, 0), L'\0');
    const DWORD length = full.empty() ? 0 : GetLongPathNameW(known.c_str(), full.data(), static_cast<DWORD>(full.size()));
    if (length > 0 && length < full.size())
      return lower(full.substr(0, length) + text.substr(end));
  }
  return lower(text);
}

} // namespace

bool pathInside(const fs::path& file, const fs::path& folder)
{
  const std::wstring base = comparable(folder), path = comparable(file);
  return !base.empty() && path.size() > base.size() && path.starts_with(base) && path[base.size()] == L'\\';
}

fs::path commandExecutable(const std::wstring& command)
{
  const size_t start = command.find_first_not_of(L" \t");
  if (start == std::wstring::npos)
    return {};
  if (command[start] == L'"') {
    const size_t end = command.find(L'"', start + 1);
    return end == std::wstring::npos ? fs::path() : fs::path(command.substr(start + 1, end - start - 1));
  }
  const size_t extension = lower(command).find(L".exe", start);
  if (extension != std::wstring::npos)
    return command.substr(start, extension + 4 - start);
  return command.substr(start, command.find_first_of(L" \t", start) - start);
}

std::vector<LoginItem> loginItemsInside(const fs::path& folder, const LoginItemKeys& keys)
{
  std::vector<LoginItem> items;
  const Key key(keys.root, keys.run, KEY_QUERY_VALUE);
  if (!key.value)
    return items;
  DWORD longestName = 0, longestData = 0;
  RegQueryInfoKeyW(key.value, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &longestName, &longestData,
                   nullptr, nullptr);
  std::vector<wchar_t> name(longestName + 1), data(longestData / sizeof(wchar_t) + 2);
  for (DWORD index = 0;; ++index) {
    DWORD nameSize = static_cast<DWORD>(name.size()), dataSize = longestData, type = 0;
    const LSTATUS status = RegEnumValueW(key.value, index, name.data(), &nameSize, nullptr, &type,
                                         reinterpret_cast<BYTE*>(data.data()), &dataSize);
    if (status == ERROR_NO_MORE_ITEMS)
      return items;
    if (status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ))
      continue;
    data[dataSize / sizeof(wchar_t)] = L'\0';
    LoginItem item{std::wstring(name.data(), nameSize), data.data(), {}};
    item.executable = commandExecutable(item.command);
    if (pathInside(item.executable, folder))
      items.push_back(std::move(item));
  }
}

void removeLoginItem(const std::wstring& name, const LoginItemKeys& keys)
{
  for (const std::wstring& path : {keys.run, keys.approved}) {
    const Key key(keys.root, path, KEY_SET_VALUE);
    if (key.value)
      RegDeleteValueW(key.value, name.c_str());
  }
}

} // namespace shard::update
