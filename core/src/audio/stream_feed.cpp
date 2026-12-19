#include "audio/stream_feed.h"

#include <cstring>

namespace shard::audio {

StreamFeed::StreamFeed() : samples_(static_cast<size_t>(kCapacityFrames) * 2) {}

bool StreamFeed::push(const CapturePacket& packet)
{
  const uint64_t slot = slotWrite_.load(std::memory_order_relaxed);
  if (slot - slotRead_.load(std::memory_order_acquire) >= kSlots) {
    lost_ = true;
    return false;
  }
  // Packets are stored contiguously; one that would wrap starts over at the
  // beginning and the unused tail counts as consumed with it.
  uint64_t start = sampleWrite_;
  const uint32_t stored = packet.samples ? packet.frames : 0;
  uint32_t offset = static_cast<uint32_t>(start % kCapacityFrames);
  if (offset + stored > kCapacityFrames) {
    start += kCapacityFrames - offset;
    offset = 0;
  }
  if (stored > kCapacityFrames || start + stored - sampleRead_.load(std::memory_order_acquire) > kCapacityFrames) {
    lost_ = true;
    return false;
  }
  Slot& target = slots_[slot % kSlots];
  target.packet = packet;
  target.offset = offset;
  target.sampleEnd = start + stored;
  if (stored) {
    float* samples = samples_.data() + static_cast<size_t>(offset) * 2;
    std::memcpy(samples, packet.samples, static_cast<size_t>(stored) * 2 * sizeof(float));
    target.packet.samples = samples;
  }
  if (lost_) {
    target.packet.discontinuity = true;
    lost_ = false;
  }
  sampleWrite_ = start + stored;
  slotWrite_.store(slot + 1, std::memory_order_release);
  return true;
}

bool StreamFeed::front(CapturePacket& packet) const
{
  const uint64_t slot = slotRead_.load(std::memory_order_relaxed);
  if (slot == slotWrite_.load(std::memory_order_acquire))
    return false;
  packet = slots_[slot % kSlots].packet;
  return true;
}

void StreamFeed::pop()
{
  const uint64_t slot = slotRead_.load(std::memory_order_relaxed);
  sampleRead_.store(slots_[slot % kSlots].sampleEnd, std::memory_order_release);
  slotRead_.store(slot + 1, std::memory_order_release);
}

} // namespace shard::audio
