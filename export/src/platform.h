// The few things the worker needs from the OS. Implemented in windows/ and
// linux/.
#pragma once

#include <filesystem>

namespace shard::exporter {

// Exports run while the user plays: the game goes first on CPU and GPU.
void lowerPriority();

// Renames without ever replacing a file. False when `to` exists or it failed.
bool renameNew(const std::filesystem::path& from, const std::filesystem::path& to);

// UTF-8 arguments and unbuffered binary stdin and stdout.
void prepareStreams();

} // namespace shard::exporter
