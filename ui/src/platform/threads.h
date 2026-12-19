#pragma once

#include <cstdint>
#include <string>

namespace shard::ui::platform {

// Names the calling thread for debuggers and crash dumps.
void setThreadName(const std::string& name);
uint32_t currentProcessId();

} // namespace shard::ui::platform
