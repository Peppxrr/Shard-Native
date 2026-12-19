#include "media/packet.h"

#include <cstring>

namespace shard {

PacketBuffer PacketBuffer::copyOf(const uint8_t* bytes, size_t size)
{
  // libavformat's parsers may read a few bytes past the end of a payload.
  constexpr size_t kPadding = 64; // AV_INPUT_BUFFER_PADDING_SIZE
  auto* copy = new uint8_t[size + kPadding];
  if (size)
    std::memcpy(copy, bytes, size);
  std::memset(copy + size, 0, kPadding);
  return {std::shared_ptr<const uint8_t>(copy, std::default_delete<const uint8_t[]>()), size};
}

} // namespace shard
