#include "runtime/memory.h"

#include <windows.h>

#include <malloc.h>

namespace shard::ui {

void returnFreeMemory()
{
  _heapmin();
  SetProcessWorkingSetSizeEx(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1), 0);
}

} // namespace shard::ui
