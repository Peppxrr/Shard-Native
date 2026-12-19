// Places one capture stream on the media clock.
//
// Every device has its own crystal, delivers in its own packet sizes and is
// woken late by a busy system. This class turns that into samples for exactly
// the media clock range the mixer asks for:
//
//  - Placement: the first packet, and the first one after a gap, is put where
//    its capture timestamp says. Missing time is silence.
//  - Jitter: packets that continue the stream are appended without a seam.
//    Their timestamps only feed a low-pass filter (0.5 s), never the position.
//  - Drift: a critically damped loop (2 s) turns the filtered offset into a
//    read speed within 0.2 % of normal, interpolated at fractional positions.
//    The speed changes, samples are never dropped or repeated, so correction
//    cannot click. Oscillators are off by well under 0.05 %.
//  - Real jumps (25 ms against device timestamps, 70 ms as in libobs against
//    arrival times) are placed again, with short ramps where the cut would
//    otherwise be audible.
//  - A device that reports no usable timestamps is placed by arrival time,
//    which is what the old core did for every device.
//  - A device whose data arrives too late for the mixer's fixed buffering is
//    itself played later by the missing amount. Other sources and the latency
//    of the mix are unaffected.
//
// Not thread safe: the mix thread owns it. No allocation after construction.
#pragma once

#include "audio/stream_feed.h"

#include <cstdint>
#include <vector>

namespace shard::audio {

class SourceTimeline {
public:
  struct Stats {
    double correctionPpm = 0; // current read speed, relative to normal
    double offsetFrames = 0;  // filtered distance from the ideal position
    double delayFrames = 0;   // extra delay of a device that delivers late
    bool arrivalTimed = false;
    uint64_t lateFrames = 0; // dropped because their time was already mixed
    uint32_t gaps = 0;       // times the stream ran dry
    uint32_t resyncs = 0;    // placed again while playing
  };

  // `mixLatencyFrames`: how long after its last sample a block is mixed.
  explicit SourceTimeline(double mixLatencyFrames);

  // Sets the position of the next read(). Call before push(): placement is
  // relative to what is still to be mixed.
  void seek(int64_t firstSample);
  // False while the packet lies too far ahead of the next read, which happens
  // when the mixer catches up after a stall; offer it again after the read.
  bool wants(const CapturePacket& packet) const;
  void push(const CapturePacket& packet);

  // Writes the source's audio for [firstSample, firstSample + frames) as
  // interleaved stereo. Returns false, leaving `out` untouched, when the whole
  // range is silent.
  bool read(int64_t firstSample, float* out, int frames);

  const Stats& stats() const { return stats_; }

  static constexpr uint32_t kMaxPacketFrames = 4800;

private:
  static constexpr uint32_t kRingFrames = 32768; // power of two

  double queued() const { return static_cast<double>(write_) - read_; }
  // Media clock position at which the queued audio ends.
  double scheduledEnd() const { return static_cast<double>(next_) + queued(); }

  bool captureTime(const CapturePacket& packet, double& at);
  void adaptDelay(const CapturePacket& packet, double at);
  void place(const CapturePacket& packet, double at);
  void append(const CapturePacket& packet, uint32_t skip, bool cutIn);
  void appendSilence(uint64_t frames);
  void truncate(uint64_t frames);
  void rampOutTail();
  float* frameAt(uint64_t index);
  void storeFrame(uint64_t index, float left, float right);

  const double mixLatency_;
  std::vector<float> ring_;
  uint64_t write_;       // stream index of the next frame to store
  double read_;          // stream index played at media clock position next_
  uint64_t loudEnd_ = 0; // stream index after the last non-silent packet
  int64_t next_ = 0;     // first media clock sample that was not mixed yet
  bool active_ = false;  // queued audio exists and continues the stream

  double offset_ = 0;     // filtered: positive = should be played later
  uint32_t observations_ = 0;
  double drift_ = 0;      // integral part of the read speed correction
  uint32_t outliers_ = 0;
  double lastArrival_ = 0;

  uint32_t badTimestamps_ = 0;
  double firstBadArrival_ = 0;

  double delay_ = 0;
  uint32_t lateEvents_ = 0;
  double lastLateArrival_ = 0;
  double neededDelay_ = 0;
  double slackWindowStart_ = 0;
  double minSlack_ = 0;

  Stats stats_;
};

} // namespace shard::audio
