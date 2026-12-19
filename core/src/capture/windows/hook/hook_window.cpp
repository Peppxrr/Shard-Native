// Derived from OBS Studio 32.2.1 libobs/util/windows/window-helpers.c and
// plugins/win-capture/{game-capture,nt-stuff}.c, GPL-2.0-or-later, Copyright
// (C) Lain Bailey and the OBS Studio contributors.
#include "capture/windows/hook/hook_window.h"

#include "capture/windows/hook/hook_handle.h"
#include "platform/windows/win_util.h"

#include <winternl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <utility>
#include <vector>

namespace shard::hook {

namespace {

using win::utf8FromWide;

std::wstring wideFromUtf8(std::string_view text)
{
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring wide(static_cast<size_t>(std::max(length, 0)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
  return wide;
}

bool equalsIgnoreCase(std::string_view a, std::string_view b)
{
  const std::wstring wideA = wideFromUtf8(a), wideB = wideFromUtf8(b);
  return CompareStringOrdinal(wideA.c_str(), static_cast<int>(wideA.size()), wideB.c_str(),
                              static_cast<int>(wideB.size()), TRUE) == CSTR_EQUAL;
}

std::string windowTitle(HWND window)
{
  wchar_t title[1024] = {};
  GetWindowTextW(window, title, static_cast<int>(std::size(title)));
  return utf8FromWide(title);
}

std::string windowClass(HWND window)
{
  wchar_t name[256] = {};
  GetClassNameW(window, name, static_cast<int>(std::size(name)));
  return utf8FromWide(name);
}

bool capturableWindow(HWND window)
{
  return IsWindowVisible(window) && !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) &&
         !(GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD);
}

// The frame of a UWP app belongs to ApplicationFrameHost; the app's own window
// is the child owned by another process.
HWND appWindowInFrame(HWND frame)
{
  wchar_t name[256] = {};
  GetClassNameW(frame, name, static_cast<int>(std::size(name)));
  if (wcscmp(name, L"ApplicationFrameWindow") != 0 && wcscmp(name, L"WinUIDesktopWin32WindowClass") != 0)
    return frame;
  DWORD framePid = 0;
  GetWindowThreadProcessId(frame, &framePid);
  for (HWND child = FindWindowExW(frame, nullptr, nullptr, nullptr); child;
       child = FindWindowExW(frame, child, nullptr, nullptr)) {
    DWORD childPid = 0;
    GetWindowThreadProcessId(child, &childPid);
    if (childPid != framePid)
      return child;
  }
  return frame;
}

constexpr int kNoMatch = 0x7fffffff;

} // namespace

int windowRating(bool titleMatches, bool classMatches) { return titleMatches ? 0 : classMatches ? 1 : 2; }

bool sameFileName(std::string_view a, std::string_view b) { return equalsIgnoreCase(a, b); }

std::string processExeName(HANDLE process)
{
  wchar_t path[1024] = {};
  DWORD length = static_cast<DWORD>(std::size(path));
  if (!process || !QueryFullProcessImageNameW(process, 0, path, &length))
    return {};
  const wchar_t* slash = wcsrchr(path, L'\\');
  return utf8FromWide(slash ? slash + 1 : path);
}

std::string processExeName(uint32_t pid)
{
  return processExeName(UniqueHandle(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)).get());
}

TargetWindow findTargetWindow(const CaptureSubject& subject)
{
  TargetWindow best;
  if (subject.kind != CaptureSubject::Kind::Window || (!subject.pid && subject.exe.empty()))
    return best;

  int bestRating = kNoMatch;
  std::vector<std::pair<DWORD, bool>> exeMatches; // pid -> its exe is the subject's
  // FindWindowEx rather than EnumWindows, which hides UWP frames. The window
  // order can change during the walk, so it is bounded.
  HWND top = FindWindowExW(GetDesktopWindow(), nullptr, nullptr, nullptr);
  for (int steps = 0; top && steps < 20000; ++steps, top = FindWindowExW(GetDesktopWindow(), top, nullptr, nullptr)) {
    if (!capturableWindow(top))
      continue;
    const HWND window = appWindowInFrame(top);
    DWORD pid = 0;
    const DWORD threadId = GetWindowThreadProcessId(window, &pid);
    if (!pid || pid == GetCurrentProcessId())
      continue;
    if (subject.pid) {
      if (pid != subject.pid)
        continue;
    } else {
      auto known = std::find_if(exeMatches.begin(), exeMatches.end(), [&](const auto& entry) { return entry.first == pid; });
      if (known == exeMatches.end())
        known = exeMatches.insert(exeMatches.end(), {pid, equalsIgnoreCase(processExeName(pid), subject.exe)});
      if (!known->second)
        continue;
    }
    const int rating =
        windowRating(equalsIgnoreCase(windowTitle(window), subject.title), equalsIgnoreCase(windowClass(window), subject.cls));
    if (rating < bestRating) {
      bestRating = rating;
      best = {window, pid, threadId};
      if (rating == 0)
        break;
    }
  }
  return best;
}

bool windowBelongsTo(HWND window, uint32_t pid)
{
  DWORD owner = 0;
  return window && GetWindowThreadProcessId(window, &owner) && owner == pid;
}

bool hookBlockedExe(std::string_view exe)
{
  // game-capture.c blacklisted_exes: the shell, browsers and launchers draw
  // with D3D but are never the game, and some of them react badly to hooks.
  static constexpr std::array<std::string_view, 20> kBlocked = {
      "explorer.exe", "steam.exe", "battle.net.exe", "galaxyclient.exe", "skype.exe", "uplay.exe", "origin.exe",
      "devenv.exe", "taskmgr.exe", "chrome.exe", "discord.exe", "firefox.exe", "systemsettings.exe",
      "applicationframehost.exe", "cmd.exe", "shellexperiencehost.exe", "winstore.app.exe", "searchui.exe",
      "lockapp.exe", "windowsinternal.composableshell.experiences.textinput.inputapp.exe"};
  return std::any_of(kBlocked.begin(), kBlocked.end(),
                     [&](std::string_view blocked) { return equalsIgnoreCase(exe, blocked); });
}

bool threadSuspended(uint32_t pid, uint32_t threadId)
{
  using Query = NTSTATUS(NTAPI*)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG);
  static const auto query = reinterpret_cast<Query>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
  constexpr NTSTATUS kLengthMismatch = static_cast<NTSTATUS>(0xC0000004L);
  constexpr ULONG kStateWaiting = 5, kReasonSuspended = 5;
  if (!query)
    return false;

  std::vector<std::byte> buffer(512 * 1024);
  NTSTATUS status = kLengthMismatch;
  for (int attempt = 0; attempt < 8 && status == kLengthMismatch; ++attempt) {
    ULONG needed = 0;
    status = query(SystemProcessInformation, buffer.data(), static_cast<ULONG>(buffer.size()), &needed);
    if (status == kLengthMismatch)
      buffer.resize(std::max<size_t>(needed, buffer.size()) + 512 * 1024);
  }
  if (status < 0)
    return false;

  for (const std::byte* at = buffer.data();;) {
    const auto* process = reinterpret_cast<const SYSTEM_PROCESS_INFORMATION*>(at);
    if (process->UniqueProcessId == ULongToHandle(pid)) {
      const auto* threads = reinterpret_cast<const SYSTEM_THREAD_INFORMATION*>(process + 1);
      for (ULONG i = 0; i < process->NumberOfThreads; ++i)
        if (threads[i].ClientId.UniqueThread == ULongToHandle(threadId))
          return threads[i].ThreadState == kStateWaiting && threads[i].WaitReason == kReasonSuspended;
      return false;
    }
    if (!process->NextEntryOffset)
      return false;
    at += process->NextEntryOffset;
  }
}

} // namespace shard::hook
