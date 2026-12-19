// Helper protocol of OBS Studio 32.2.1 plugins/win-capture/game-capture.c and
// inject-helper (GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS Studio
// contributors).
//
// OBS performs the remote-thread variant inside its own process when the
// architectures match. Shard always asks the helper: the technique is the same
// and the core needs no code that writes to another process.
#include "capture/windows/hook/hook_injector.h"

#include "capture/windows/hook/hook_process.h"

namespace shard::hook {

UniqueHandle launchInjectHelper(const HookPayload& payload, const HelperLaunch& launch, std::string& error,
                                bool& payloadRejected)
{
  const auto helper = payload.injectHelper(launch.is64Bit);
  const auto dll = payload.hookDll(launch.is64Bit);
  FileCheck check = FileCheck::Ok;
  const UniqueHandle helperFile = payload.openVerified(helper, error, &check);
  const UniqueHandle dllFile = helperFile ? payload.openVerified(dll, error, &check) : UniqueHandle();
  payloadRejected = check == FileCheck::Rejected;
  if (!dllFile)
    return {};

  // inject-helper "<dll>" <use SetWindowsHookEx> <thread id | process id>
  const std::wstring arguments = L"\"" + dll.native() + L"\" " +
                                 (launch.remoteThread ? L"0 " + std::to_wstring(launch.pid)
                                                      : L"1 " + std::to_wstring(launch.threadId));
  // The helper inherits the two file handles. That ties the lock to its
  // lifetime, also when this source or the whole core goes away first.
  return startHelperProgram(helper, arguments, {helperFile.get(), dllFile.get()}, nullptr, error);
}

std::string injectHelperError(uint32_t exitCode)
{
  switch (static_cast<int32_t>(exitCode)) {
  case -1: return "the target did not load the hook";
  case -2: return "invalid parameters";
  case -3: return "cannot open the target process";
  case -4: return "injection failed";
  case ERROR_ACCESS_DENIED: return "access denied (5); the target runs with higher privileges or is protected";
  default: return "error " + std::to_string(static_cast<int32_t>(exitCode));
  }
}

} // namespace shard::hook
