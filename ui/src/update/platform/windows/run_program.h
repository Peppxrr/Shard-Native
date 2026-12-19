#pragma once

// Runs another program without a window and waits for it.

#include "update/running_program.h"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::update {

// The command line CreateProcess gets. NSIS reads "_?=<folder>" literally up
// to the end of the line, so it is never quoted and must come last.
std::wstring programCommandLine(const std::filesystem::path& program, const std::vector<std::string>& arguments);

// Null when it could not be started.
std::unique_ptr<RunningProgram> startProgram(const std::filesystem::path& program,
                                             const std::vector<std::string>& arguments);

// The exit code, or nothing when the program could not be started or still
// ran after the limit.
std::optional<int> runProgram(const std::filesystem::path& program, const std::vector<std::string>& arguments,
                              std::chrono::milliseconds limit);

} // namespace shard::update
