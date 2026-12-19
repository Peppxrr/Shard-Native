// Opens the hook's named kernel objects of one target process.
//
// Ported from OBS Studio 32.2.1 plugins/win-capture/app-helpers.c, nt-stuff.c
// and hook-helpers.h, GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS
// Studio contributors.
#pragma once

#include "capture/windows/hook/hook_handle.h"

#include <cstdint>
#include <string>

namespace shard::hook {

class TargetObjects {
public:
  TargetObjects() = default;
  // `process` needs PROCESS_QUERY_(LIMITED_)INFORMATION. UWP games run in an
  // app container, whose objects live in a directory of their own that only
  // the native API can name.
  TargetObjects(HANDLE process, uint32_t pid);

  uint32_t pid() const { return pid_; }
  bool appContainer() const { return !directory_.empty(); }

  // `base` is one of the kEvent*/kMutex*/kMap* names; the pid is appended.
  // On failure the handle is empty and GetLastError() is set.
  UniqueHandle openEvent(const wchar_t* base) const;
  UniqueHandle openMutex(const wchar_t* base) const;
  UniqueHandle createMutex(const wchar_t* base) const;
  UniqueHandle openInfoMap() const;
  UniqueHandle openTextureMap(uint64_t rootWindow, uint32_t mapId) const;

private:
  UniqueHandle openMap(const std::wstring& name) const;

  uint32_t pid_ = 0;
  std::wstring directory_; // "\Sessions\<n>\AppContainerNamedObjects\<sid>\", or empty
};

} // namespace shard::hook
