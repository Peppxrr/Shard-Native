// Derived from OBS Studio 32.2.1 plugins/win-capture/app-helpers.c and
// nt-stuff.c, GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS Studio
// contributors.
#include "capture/windows/hook/hook_objects.h"

#include "capture/windows/hook/hook_protocol.h"

#include <winternl.h>
#include <sddl.h>

#include <vector>

namespace shard::hook {

namespace {

template <typename Function> Function ntFunction(const char* name)
{
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  return ntdll ? reinterpret_cast<Function>(reinterpret_cast<void*>(GetProcAddress(ntdll, name))) : nullptr;
}

using NtOpen = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
using NtCreateMutant = NTSTATUS(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, BOOLEAN);
using NtToWin32 = ULONG(NTAPI*)(NTSTATUS);

template <typename Call> UniqueHandle ntNamed(const std::wstring& path, Call call)
{
  UNICODE_STRING name = {};
  name.Buffer = const_cast<PWSTR>(path.c_str());
  name.Length = static_cast<USHORT>(path.size() * sizeof(wchar_t));
  name.MaximumLength = static_cast<USHORT>(name.Length + sizeof(wchar_t));
  OBJECT_ATTRIBUTES attributes;
  InitializeObjectAttributes(&attributes, &name, 0, nullptr, nullptr);
  HANDLE handle = nullptr;
  const NTSTATUS status = call(&handle, &attributes);
  if (status >= 0)
    return UniqueHandle(handle);
  static const auto toWin32 = ntFunction<NtToWin32>("RtlNtStatusToDosError");
  SetLastError(toWin32 ? toWin32(status) : ERROR_GEN_FAILURE);
  return {};
}

UniqueHandle ntOpen(NtOpen open, const std::wstring& path, ACCESS_MASK access)
{
  if (!open) {
    SetLastError(ERROR_PROC_NOT_FOUND);
    return {};
  }
  return ntNamed(path, [&](PHANDLE handle, POBJECT_ATTRIBUTES attributes) { return open(handle, access, attributes); });
}

std::wstring appContainerDirectory(HANDLE process, uint32_t pid)
{
  HANDLE rawToken = nullptr;
  if (!OpenProcessToken(process, TOKEN_QUERY, &rawToken))
    return {};
  const UniqueHandle token(rawToken);

  DWORD isAppContainer = 0, size = 0;
  if (!GetTokenInformation(token.get(), TokenIsAppContainer, &isAppContainer, sizeof(isAppContainer), &size) ||
      !isAppContainer)
    return {};
  GetTokenInformation(token.get(), TokenAppContainerSid, nullptr, 0, &size);
  std::vector<std::byte> buffer(size);
  if (buffer.empty() || !GetTokenInformation(token.get(), TokenAppContainerSid, buffer.data(), size, &size))
    return {};
  const auto* info = reinterpret_cast<const TOKEN_APPCONTAINER_INFORMATION*>(buffer.data());
  LPWSTR sid = nullptr;
  if (!info->TokenAppContainer || !ConvertSidToStringSidW(info->TokenAppContainer, &sid))
    return {};
  // The target's own session, not the console's: they differ over RDP.
  DWORD session = 0;
  if (!ProcessIdToSessionId(pid, &session))
    session = WTSGetActiveConsoleSessionId();
  std::wstring directory = L"\\Sessions\\" + std::to_wstring(session) + L"\\AppContainerNamedObjects\\" + sid + L"\\";
  LocalFree(sid);
  return directory;
}

} // namespace

TargetObjects::TargetObjects(HANDLE process, uint32_t pid)
    : pid_(pid), directory_(appContainerDirectory(process, pid))
{
}

UniqueHandle TargetObjects::openEvent(const wchar_t* base) const
{
  constexpr DWORD access = EVENT_MODIFY_STATE | SYNCHRONIZE;
  const std::wstring name = objectName(base, pid_);
  if (!appContainer())
    return UniqueHandle(OpenEventW(access, FALSE, name.c_str()));
  static const auto open = ntFunction<NtOpen>("NtOpenEvent");
  return ntOpen(open, directory_ + name, access);
}

UniqueHandle TargetObjects::openMutex(const wchar_t* base) const
{
  const std::wstring name = objectName(base, pid_);
  if (!appContainer())
    return UniqueHandle(OpenMutexW(SYNCHRONIZE, FALSE, name.c_str()));
  static const auto open = ntFunction<NtOpen>("NtOpenMutant");
  return ntOpen(open, directory_ + name, SYNCHRONIZE);
}

UniqueHandle TargetObjects::createMutex(const wchar_t* base) const
{
  const std::wstring name = objectName(base, pid_);
  if (!appContainer())
    return UniqueHandle(CreateMutexW(nullptr, FALSE, name.c_str()));
  static const auto create = ntFunction<NtCreateMutant>("NtCreateMutant");
  if (!create) {
    SetLastError(ERROR_PROC_NOT_FOUND);
    return {};
  }
  return ntNamed(directory_ + name, [&](PHANDLE handle, POBJECT_ATTRIBUTES attributes) {
    return create(handle, SYNCHRONIZE, attributes, FALSE);
  });
}

UniqueHandle TargetObjects::openMap(const std::wstring& name) const
{
  constexpr DWORD access = FILE_MAP_READ | FILE_MAP_WRITE;
  if (!appContainer())
    return UniqueHandle(OpenFileMappingW(access, FALSE, name.c_str()));
  static const auto open = ntFunction<NtOpen>("NtOpenSection");
  return ntOpen(open, directory_ + name, access);
}

UniqueHandle TargetObjects::openInfoMap() const { return openMap(objectName(kMapHookInfo, pid_)); }

UniqueHandle TargetObjects::openTextureMap(uint64_t rootWindow, uint32_t mapId) const
{
  return openMap(textureMapName(rootWindow, mapId));
}

} // namespace shard::hook
