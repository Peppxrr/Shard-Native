// Small files other programs read while Shard writes them.
#pragma once

#include <filesystem>
#include <string_view>

namespace shard::platform {

// Replaces `file` in one step, so a reader or a power cut never meets half of
// it. A file that already says `text` is left alone.
bool writeFileIfChanged(const std::filesystem::path& file, std::string_view text);

} // namespace shard::platform
