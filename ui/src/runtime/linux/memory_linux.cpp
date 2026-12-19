#include "runtime/memory.h"

#include <malloc.h>

namespace shard::ui {

void returnFreeMemory() { malloc_trim(0); }

} // namespace shard::ui
