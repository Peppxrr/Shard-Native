// Finds the window (and through it the GUI thread) of a capture subject.
//
// Ported from OBS Studio 32.2.1 libobs/util/windows/window-helpers.c and
// plugins/win-capture/{game-capture,nt-stuff}.c, GPL-2.0-or-later, Copyright
// (C) Lain Bailey and the OBS Studio contributors.
#pragma once

#include "capture_subject.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace shard::hook {

struct TargetWindow {
  HWND window = nullptr;
  uint32_t pid = 0;
  uint32_t threadId = 0;
  explicit operator bool() const { return window != nullptr; }
};

// Minimized windows count. For a UWP app this is the app's CoreWindow inside
// the ApplicationFrameHost frame, so the pid is the app's. With a pid in the
// subject only the pid is matched: the caller has to check the program, because
// Windows reuses pids.
TargetWindow findTargetWindow(const CaptureSubject& subject);

// True while the window exists and still belongs to the pid (HWNDs are reused).
bool windowBelongsTo(HWND window, uint32_t pid);

// "game.exe", or "" when the process cannot be queried.
std::string processExeName(HANDLE process);
std::string processExeName(uint32_t pid);

// Compares UTF-8 file names the way Windows does, ignoring case.
bool sameFileName(std::string_view a, std::string_view b);

// Shell, browser and launcher processes OBS never hooks.
bool hookBlockedExe(std::string_view exe);

// A suspended GUI thread cannot load the hook (launchers and UWP start games
// suspended).
bool threadSuspended(uint32_t pid, uint32_t threadId);

// How well a window of the right process matches; lower is better, 0 ends the
// search. Games rewrite their titles, so the class breaks the tie between a
// game window and helper windows of the same process.
int windowRating(bool titleMatches, bool classMatches);

} // namespace shard::hook
