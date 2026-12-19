#include "capture/windows/hook/hook_process.h"

#include <cstddef>
#include <vector>

namespace shard::hook {

UniqueHandle startHelperProgram(const std::filesystem::path& program, const std::wstring& arguments,
                                std::initializer_list<HANDLE> inherited, HANDLE output, std::string& error)
{
  std::vector<HANDLE> handles(inherited);
  if (output)
    handles.push_back(output);

  SIZE_T attributeSize = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
  std::vector<std::byte> attributeStorage(attributeSize);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize)) {
    error = "process attributes failed (" + std::to_string(GetLastError()) + ")";
    return {};
  }
  STARTUPINFOEXW startup = {};
  startup.StartupInfo.cb = sizeof(startup);
  startup.lpAttributeList = attributes;
  if (output) {
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = output;
  }
  std::wstring command = L"\"" + program.native() + L"\"";
  if (!arguments.empty())
    command += L" " + arguments;

  for (const HANDLE handle : handles)
    SetHandleInformation(handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  PROCESS_INFORMATION info = {};
  const BOOL started =
      UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                handles.size() * sizeof(HANDLE), nullptr, nullptr) &&
      CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE,
                     CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &info);
  const DWORD code = GetLastError();
  for (const HANDLE handle : handles)
    SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0);
  DeleteProcThreadAttributeList(attributes);
  if (!started) {
    error = "cannot start " + program.filename().string() + " (" + std::to_string(code) + ")";
    return {};
  }
  CloseHandle(info.hThread);
  return UniqueHandle(info.hProcess);
}

} // namespace shard::hook
