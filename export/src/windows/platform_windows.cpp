#include "../platform.h"

#include <windows.h>

#include <winternl.h> // NTSTATUS, which d3dkmthk.h expects

#include <d3dkmthk.h>

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <io.h>

namespace shard::exporter {

void lowerPriority()
{
  SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
  // Documented in d3dkmthk.h, exported by gdi32. Decoding and scaling on the
  // GPU then wait for the game's frames. A refusal only costs that.
  if (const HMODULE gdi = GetModuleHandleW(L"gdi32.dll")) {
    const auto set = reinterpret_cast<PFND3DKMT_SETPROCESSSCHEDULINGPRIORITYCLASS>(
        reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTSetProcessSchedulingPriorityClass")));
    if (set)
      set(GetCurrentProcess(), D3DKMT_SCHEDULINGPRIORITYCLASS_BELOW_NORMAL);
  }
}

bool renameNew(const std::filesystem::path& from, const std::filesystem::path& to)
{
  return MoveFileExW(from.c_str(), to.c_str(), 0) != 0;
}

void prepareStreams()
{
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  _putenv_s("SVT_LOG", "1"); // SVT-AV1 otherwise prints its settings
  // A missing disk or codec must not open a dialog nobody sees.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
}

} // namespace shard::exporter
