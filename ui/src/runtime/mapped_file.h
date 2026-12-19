#pragma once

#include <RmlUi/Core/Types.h>

#include <filesystem>

namespace shard::ui {

// Maps a file read-only until the process ends. Empty on failure.
Rml::Span<const Rml::byte> mapFileForever(const std::filesystem::path& path);

} // namespace shard::ui
