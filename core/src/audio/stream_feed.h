// Hand-off from one capture thread to the mix thread.
//
// Single producer, single consumer, lock-free and preallocated: a capture
// callback can never be delayed by the mixer, and the mixer never waits for a
// device. The capture side only converts to 48 kHz stereo and timestamps; all
// placement on the media clock happens in SourceTimeline on the mix thread.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace shard::audio {

// Media clock positions are in samples (microseconds * 0.048). A double still
// resolves 1/10000 sample after 100 days of uptime.
inline double mediaSamplesFromUs(double us) { return us * 0.048; }
inline double mediaSamplesFromNs(double ns) { return ns * 0.000048; }

struct CapturePacket {
  const float* samples = nullptr; // interleaved stereo at 48 kHz; null means silence
  uint32_t frames = 0;
  double capturedAt = 0; // media clock position of the first frame, from the device
  double arrivedAt = 0;  // media clock position when the packet was read
  bool deviceTime = true;      // capturedAt is valid
  bool discontinuity = false;  // the device reports lost data, or the stream just started
};

class StreamFeed {
public:
  // Holds one second, so a mix thread that was held up loses nothing.
  static constexpr uint32_t kCapacityFrames = 48000;

  StreamFeed();

  // Capture thread. Returns false, and marks the next packet as a
  // discontinuity, when the mixer stopped reading.
  bool push(const CapturePacket& packet);

  // Mix thread. The packet returned by front() stays valid until pop().
  bool front(CapturePacket& packet) const;
  void pop();

private:
  struct Slot {
    CapturePacket packet;
    uint32_t offset = 0;
    uint64_t sampleEnd = 0;
  };
  static constexpr size_t kSlots = 512;

  std::vector<float> samples_;
  std::array<Slot, kSlots> slots_;
  std::atomic<uint64_t> slotWrite_{0};
  uint64_t sampleWrite_ = 0; // capture thread only
  bool lost_ = false;        // capture thread only
  std::atomic<uint64_t> slotRead_{0};
  std::atomic<uint64_t> sampleRead_{0};
};

} // namespace shard::audio
