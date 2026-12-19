// Names on the web can lead anywhere, also to the router or to a program on this
// PC. This says which addresses really are on the internet.
#pragma once

#include <cstdint>
#include <span>

namespace shard::ui::themes {

// 4 bytes for IPv4 or 16 for IPv6, in network order. False for private, local,
// shared, test, multicast and reserved addresses, also inside of IPv6 ones.
bool isPublicAddress(std::span<const uint8_t> address);

} // namespace shard::ui::themes
