// Starts the payload's helper programs.
#pragma once

#include "capture/windows/hook/hook_handle.h"

#include <filesystem>
#include <initializer_list>
#include <string>

namespace shard::hook {

// No window, and nothing inherited but `inherited` and `output` (its stdout,
// may be null): inheriting everything would hand the program the core's sockets
// and pipes. An empty handle and `error` on failure.
UniqueHandle startHelperProgram(const std::filesystem::path& program, const std::wstring& arguments,
                                std::initializer_list<HANDLE> inherited, HANDLE output, std::string& error);

} // namespace shard::hook
