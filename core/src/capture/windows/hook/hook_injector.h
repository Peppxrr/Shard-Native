// Loads the signed graphics hook into a game through OBS's own signed helper.
#pragma once

#include "capture/windows/hook/hook_handle.h"
#include "capture/windows/hook/hook_payload.h"

#include <cstdint>
#include <string>

namespace shard::hook {

struct HelperLaunch {
  bool is64Bit = true;
  // false: the helper installs a WH_GETMESSAGE hook on the target's GUI thread
  // with SetWindowsHookEx, so Windows itself maps the DLL ("anti_cheat_hook"
  // in OBS, always on in Shard). This needs no access to the game's memory.
  // true: LoadLibrary through a remote thread. OBS uses it for UWP apps, whose
  // app container does not take window hooks.
  bool remoteThread = false;
  uint32_t pid = 0;
  uint32_t threadId = 0;
};

// Verifies helper and DLL, then starts the helper. Both files stay locked
// against changes until the helper has exited, which is the time in which the
// game can load the DLL. An empty handle and `error` on failure;
// `payloadRejected` tells a wrong file, which a later attempt cannot fix, from
// a failure that can pass.
UniqueHandle launchInjectHelper(const HookPayload& payload, const HelperLaunch& launch, std::string& error,
                                bool& payloadRejected);

// The helper's exit code in words.
std::string injectHelperError(uint32_t exitCode);

} // namespace shard::hook
