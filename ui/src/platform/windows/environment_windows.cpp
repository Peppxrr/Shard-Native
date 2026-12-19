#include "platform/environment.h"

#include "platform/windows/win_util.h"

#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>

namespace shard::ui::platform {

namespace {

std::string knownFolder(const KNOWNFOLDERID& id)
{
  PWSTR path = nullptr;
  std::string out;
  if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path)))
    out = narrow(path);
  CoTaskMemFree(path);
  return out;
}

std::wstring regionSetting(LCTYPE type)
{
  wchar_t value[128] = {};
  GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, type, value, 128);
  return value;
}

// The user's long date without the weekday and with short month names:
// "dddd, d. MMMM yyyy" -> "d. MMM yyyy".
std::wstring shortDatePicture()
{
  std::wstring picture = regionSetting(LOCALE_SLONGDATE), out;
  bool quoted = false;
  for (size_t i = 0; i < picture.size();) {
    const wchar_t c = picture[i];
    size_t run = 1;
    while (i + run < picture.size() && picture[i + run] == c)
      ++run;
    if (c == L'\'') {
      quoted ^= run % 2 == 1;
      out.append(run, c);
    } else if (quoted) {
      out.append(run, c);
    } else if (c == L'd' && run >= 3) {
      // weekday: left out, together with what separates it from the rest
      if (out.empty()) {
        i += run;
        while (i < picture.size() && (picture[i] == L',' || picture[i] == L' ' || picture[i] == L'.'))
          ++i;
        continue;
      }
      while (!out.empty() && (out.back() == L',' || out.back() == L' '))
        out.pop_back();
    } else {
      out.append(c == L'M' ? std::min<size_t>(run, 3) : run, c);
    }
    i += run;
  }
  return out;
}

} // namespace

std::string executablePath()
{
  std::wstring path(32768, L'\0');
  path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
  return narrow(path);
}

std::string desktopFolder() { return knownFolder(FOLDERID_Desktop); }
std::string documentsFolder() { return knownFolder(FOLDERID_Documents); }

std::vector<RunningProgram> runningPrograms()
{
  std::map<std::string, RunningProgram> programs;
  std::map<DWORD, RunningProgram*> owners;
  const Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  PROCESSENTRY32W entry{sizeof(entry)};
  for (BOOL more = Process32FirstW(snapshot.get(), &entry); more; more = Process32NextW(snapshot.get(), &entry)) {
    std::wstring name = entry.szExeFile;
    CharLowerBuffW(name.data(), static_cast<DWORD>(name.size()));
    if (!name.ends_with(L".exe"))
      continue; // "[System Process]", "Registry"
    auto& program = programs[narrow(name)];
    if (program.exe.empty())
      program = {narrow(name), static_cast<int>(entry.th32ProcessID), {}};
    owners[entry.th32ProcessID] = &program;
  }
  EnumWindows(
      [](HWND window, LPARAM data) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        auto& known = *reinterpret_cast<std::map<DWORD, RunningProgram*>*>(data);
        const auto it = known.find(pid);
        if (it == known.end() || !it->second->title.empty() || !IsWindowVisible(window) || GetWindow(window, GW_OWNER))
          return TRUE;
        wchar_t title[256];
        // Reads the title the window manager keeps, so a hung program cannot
        // hold this up.
        if (const int length = GetWindowTextW(window, title, 256); length > 0) {
          it->second->title = narrow({title, static_cast<size_t>(length)});
          it->second->pid = static_cast<int>(pid);
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&owners));
  std::vector<RunningProgram> out;
  for (auto& [name, program] : programs)
    out.push_back(std::move(program));
  return out;
}

std::string programPath(int pid)
{
  const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid)));
  std::wstring path(32768, L'\0');
  DWORD length = static_cast<DWORD>(path.size());
  if (!process || !QueryFullProcessImageNameW(process.get(), 0, path.data(), &length))
    return {};
  path.resize(length);
  return narrow(path);
}

std::string regionName()
{
  wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
  const int length = GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH);
  return length > 1 ? narrow({name, static_cast<size_t>(length - 1)}) : "en-US";
}

LocalTime formatLocalTime(int64_t epochMs)
{
  const int64_t ticks = epochMs * 10000 + 116444736000000000; // since 1601
  const FILETIME time{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
  SYSTEMTIME utc{}, local{};
  if (ticks < 0 || !FileTimeToSystemTime(&time, &utc) || !SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &local))
    return {};
  const auto date = [&](const std::wstring& picture) {
    wchar_t text[128] = {};
    const int length = GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &local, picture.c_str(), text, 128, nullptr);
    return length > 1 ? narrow({text, static_cast<size_t>(length - 1)}) : std::string();
  };
  LocalTime out;
  out.year = local.wYear;
  out.date = date(shortDatePicture());
  std::wstring monthDay = regionSetting(LOCALE_SMONTHDAY);
  if (const size_t at = monthDay.find(L"MMMM"); at != std::wstring::npos)
    monthDay.erase(at, 1);
  out.monthDay = date(monthDay);
  wchar_t text[64] = {};
  if (const int length = GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, nullptr, text, 64); length > 1)
    out.time = narrow({text, static_cast<size_t>(length - 1)});
  return out;
}

std::optional<media::Image> programIcon(const std::string& path)
{
  constexpr int kSize = 64;
  HICON icon = nullptr;
  UINT id = 0;
  const UINT found = PrivateExtractIconsW(widen(path).c_str(), 0, kSize, kSize, &icon, &id, 1, LR_DEFAULTCOLOR);
  if (found == 0 || found == 0xffffffff || !icon)
    return std::nullopt;
  media::Image image;
  image.width = image.height = kSize;
  image.bgra.assign(kSize * kSize * 4, 0);
  BITMAPINFO info{};
  info.bmiHeader = {sizeof(BITMAPINFOHEADER), kSize, -kSize, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
  ICONINFO parts{};
  bool ok = false;
  if (GetIconInfo(icon, &parts)) {
    const HDC screen = GetDC(nullptr);
    ok = parts.hbmColor && GetDIBits(screen, parts.hbmColor, 0, kSize, image.bgra.data(), &info, DIB_RGB_COLORS) == kSize;
    bool alpha = false;
    for (size_t i = 3; ok && !alpha && i < image.bgra.size(); i += 4)
      alpha = image.bgra[i] != 0;
    if (ok && !alpha) {
      // An icon from before alpha channels: its mask says what is see-through.
      std::vector<uint8_t> mask(image.bgra.size());
      ok = GetDIBits(screen, parts.hbmMask, 0, kSize, mask.data(), &info, DIB_RGB_COLORS) == kSize;
      for (size_t i = 0; ok && i < mask.size(); i += 4)
        image.bgra[i + 3] = mask[i] ? 0 : 255;
    }
    ReleaseDC(nullptr, screen);
    DeleteObject(parts.hbmColor);
    DeleteObject(parts.hbmMask);
  }
  DestroyIcon(icon);
  return ok ? std::optional(std::move(image)) : std::nullopt;
}

bool relaunch(const std::vector<std::string>& args, std::string& error)
{
  std::wstring command = L"\"" + widen(executablePath()) + L"\"";
  for (const auto& arg : args)
    command += L" \"" + widen(arg) + L"\"";
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION process{};
  // Out of a job that would take the new process down with this one, where the
  // job allows that.
  for (const DWORD flags : {DWORD{CREATE_BREAKAWAY_FROM_JOB}, DWORD{0}})
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &startup, &process)) {
      CloseHandle(process.hThread);
      CloseHandle(process.hProcess);
      return true;
    }
  error = windowsError(GetLastError());
  return false;
}

// The core registers its Vulkan layer itself here.
void setVkcaptureEnvironment(bool) {}
bool vkcaptureActive() { return true; }

} // namespace shard::ui::platform
