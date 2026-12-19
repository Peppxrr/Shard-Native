// Minimal deflate ZIP writer (no ZIP64: one archive stays far below 4 GiB).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace shard::ui::services {

struct ZipMember {
  std::string name; // forward slashes
  std::string data;
};

// `epochMs` becomes the members' local modification time.
std::string zipMembers(const std::vector<ZipMember>& members, int64_t epochMs);

} // namespace shard::ui::services
