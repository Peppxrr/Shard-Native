#include "themes/remote/public_address.h"

#include <algorithm>

namespace shard::ui::themes {

namespace {

struct Range {
  uint8_t start[4];
  int bits;
};

// https://www.iana.org/assignments/iana-ipv4-special-registry, and multicast
constexpr Range kNotPublic[] = {
    {{0, 0, 0, 0}, 8},       {{10, 0, 0, 0}, 8},     {{100, 64, 0, 0}, 10},  {{127, 0, 0, 0}, 8},     {{169, 254, 0, 0}, 16}, {{172, 16, 0, 0}, 12},    {{192, 0, 0, 0}, 24}, {{192, 0, 2, 0}, 24},
    {{192, 88, 99, 0}, 24}, {{192, 168, 0, 0}, 16}, {{198, 18, 0, 0}, 15}, {{198, 51, 100, 0}, 24}, {{203, 0, 113, 0}, 24}, {{224, 0, 0, 0}, 4}, {{240, 0, 0, 0}, 4},
};

bool startsWith(std::span<const uint8_t> address, std::span<const uint8_t> start, int bits)
{
  for (size_t i = 0; i < start.size() && bits > 0; ++i, bits -= 8) {
    const int mask = bits >= 8 ? 0xFF : 0xFF << (8 - bits) & 0xFF;
    if ((address[i] & mask) != (start[i] & mask))
      return false;
  }
  return true;
}

} // namespace

bool isPublicAddress(std::span<const uint8_t> address)
{
  if (address.size() == 4)
    return std::none_of(std::begin(kNotPublic), std::end(kNotPublic), [&](const Range& range) { return startsWith(address, range.start, range.bits); });
  if (address.size() != 16)
    return false;
  // IPv4 addresses in other clothes: ::ffff:a.b.c.d, and 64:ff9b::a.b.c.d of
  // networks that only speak IPv6.
  constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
  constexpr uint8_t kTranslated[12] = {0, 0x64, 0xFF, 0x9B};
  if (startsWith(address, kMapped, 96) || startsWith(address, kTranslated, 96))
    return isPublicAddress(address.subspan(12));
  // Everything on the internet is in 2000::/3. Not public in there: protocols
  // and tunnels (2001::/23, 2002::/16) and examples.
  constexpr uint8_t kInternet[] = {0x20}, kProtocols[] = {0x20, 0x01, 0x00}, kTunnel[] = {0x20, 0x02}, kExamples[] = {0x20, 0x01, 0x0D, 0xB8}, kMoreExamples[] = {0x3F, 0xFF, 0x00};
  return startsWith(address, kInternet, 3) && !startsWith(address, kProtocols, 23) && !startsWith(address, kTunnel, 16) && !startsWith(address, kExamples, 32) &&
         !startsWith(address, kMoreExamples, 20);
}

} // namespace shard::ui::themes
