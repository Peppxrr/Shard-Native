#include "audio/source_timeline.h"

#include "audio/sinc_interpolator.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace shard::audio {

namespace {

constexpr double kRate = 48000;
constexpr int kHalf = SincInterpolator::kHalf;
constexpr int kTaps = SincInterpolator::kTaps;

// Timestamps outside these bounds relative to the arrival cannot be capture
// times of the packet (seen with virtual audio drivers).
constexpr double kMaxEarly = 0.005 * kRate;
constexpr double kMaxDeviceLatency = 0.250 * kRate;
// A stream switches to arrival times only when bad timestamps persist. A burst
// read after a long stall looks the same but is over within milliseconds.
constexpr uint32_t kBadTimestampPackets = 8;
constexpr double kBadTimestampSpan = 0.2 * kRate;

constexpr double kResyncDevice = 0.025 * kRate;
constexpr double kResyncArrival = 0.070 * kRate; // libobs TS_SMOOTHING_THRESHOLD
// With the device's own report of lost data, a smaller jump is believed.
constexpr double kResyncReported = 0.002 * kRate;
constexpr uint32_t kOutliersBeforeResync = 5;

// Drift loop: critically damped at kLoop rad/s.
constexpr double kOffsetSmoothing = 0.5 * kRate;
constexpr double kLoop = 0.5;
constexpr double kMaxCorrection = 0.002;
constexpr double kMaxDrift = 0.001;

constexpr double kDelayMargin = 0.005 * kRate;
constexpr uint32_t kLateEventsBeforeDelay = 3;
constexpr double kLateEventSpacing = 0.015 * kRate; // one stall is one event
constexpr double kLateEventWindow = 10 * kRate;
constexpr double kSlackWindow = 30 * kRate;
constexpr double kDelayDecay = 0.010 * kRate;

constexpr uint64_t kRampFrames = 64;
constexpr float kAudibleEdge = 0.001f; // -60 dBFS

bool audible(const float* frame)
{
  return std::abs(frame[0]) > kAudibleEdge || std::abs(frame[1]) > kAudibleEdge;
}

} // namespace

SourceTimeline::SourceTimeline(double mixLatencyFrames)
  : mixLatency_(mixLatencyFrames), ring_(static_cast<size_t>(kRingFrames + kTaps) * 2), write_(kTaps), read_(kTaps)
{
}

float* SourceTimeline::frameAt(uint64_t index)
{
  return ring_.data() + (index & (kRingFrames - 1)) * 2;
}

void SourceTimeline::storeFrame(uint64_t index, float left, float right)
{
  const uint64_t slot = index & (kRingFrames - 1);
  ring_[slot * 2] = left;
  ring_[slot * 2 + 1] = right;
  if (slot < kTaps) { // the copy behind the end lets a filter read across it
    ring_[(slot + kRingFrames) * 2] = left;
    ring_[(slot + kRingFrames) * 2 + 1] = right;
  }
}

void SourceTimeline::seek(int64_t firstSample)
{
  if (firstSample == next_)
    return;
  // The mixer started, or skipped time after a system sleep.
  next_ = firstSample;
  active_ = false;
  read_ = static_cast<double>(write_);
}

bool SourceTimeline::wants(const CapturePacket& packet) const
{
  return queued() < kRingFrames / 2 && packet.arrivedAt - static_cast<double>(next_) < kRingFrames / 4;
}

bool SourceTimeline::captureTime(const CapturePacket& packet, double& at)
{
  const double latency = packet.arrivedAt - (packet.capturedAt + packet.frames);
  const bool plausible = packet.deviceTime && latency > -kMaxEarly && latency < kMaxDeviceLatency;
  if (!stats_.arrivalTimed) {
    if (plausible) {
      badTimestamps_ = 0;
      at = packet.capturedAt + delay_;
      return true;
    }
    if (!badTimestamps_++)
      firstBadArrival_ = packet.arrivedAt;
    if (badTimestamps_ < kBadTimestampPackets || packet.arrivedAt - firstBadArrival_ < kBadTimestampSpan)
      return false;
    stats_.arrivalTimed = true;
  }
  at = packet.arrivedAt - packet.frames + delay_;
  return true;
}

// Keeps the source's own delay just large enough for its packets to arrive
// before their block is mixed. Blocks ending at or before
// arrivedAt - mixLatency_ are already out.
void SourceTimeline::adaptDelay(const CapturePacket& packet, double at)
{
  const double slack = at - (packet.arrivedAt - mixLatency_);
  if (slack < 0) {
    if (packet.arrivedAt - lastLateArrival_ > kLateEventWindow) {
      lateEvents_ = 0;
      neededDelay_ = 0;
    }
    if (!lateEvents_ || packet.arrivedAt - lastLateArrival_ > kLateEventSpacing) {
      lateEvents_++;
      lastLateArrival_ = packet.arrivedAt;
    }
    neededDelay_ = std::max(neededDelay_, delay_ - slack + kDelayMargin);
    if (lateEvents_ >= kLateEventsBeforeDelay) {
      delay_ = neededDelay_;
      lateEvents_ = 0;
      neededDelay_ = 0;
      slackWindowStart_ = 0;
    }
  }
  if (delay_ > 0) {
    if (slackWindowStart_ == 0) {
      slackWindowStart_ = packet.arrivedAt;
      minSlack_ = slack;
    }
    minSlack_ = std::min(minSlack_, slack);
    if (packet.arrivedAt - slackWindowStart_ > kSlackWindow) {
      // A small step; the drift loop glides to the new position.
      if (minSlack_ > 2 * kDelayMargin)
        delay_ -= std::min({delay_, minSlack_ - kDelayMargin, kDelayDecay});
      slackWindowStart_ = 0;
    }
  }
  stats_.delayFrames = delay_;
}

void SourceTimeline::push(const CapturePacket& packet)
{
  if (!packet.frames || packet.frames > kMaxPacketFrames)
    return;
  const double arrivalGap = packet.arrivedAt - lastArrival_ - packet.frames;
  lastArrival_ = packet.arrivedAt;

  double at = 0;
  if (!captureTime(packet, at)) {
    if (active_)
      append(packet, 0, false);
    return;
  }
  const double delayBefore = delay_;
  adaptDelay(packet, at);
  if (delay_ > delayBefore)
    at += delay_ - delayBefore;

  if (!active_) {
    place(packet, at);
    return;
  }
  const double error = at - scheduledEnd();
  const double limit = stats_.arrivalTimed ? kResyncArrival : kResyncDevice;
  if (std::abs(error) < limit && !(packet.discontinuity && !stats_.arrivalTimed && std::abs(error) > kResyncReported)) {
    outliers_ = 0;
    observations_++;
    const double weight = std::max(packet.frames / kOffsetSmoothing, 1.0 / observations_);
    offset_ += std::min(weight, 1.0) * (error - offset_);
    append(packet, 0, false);
    return;
  }
  // Believe a jump at once when the device reports lost data, when the stream
  // really paused for that long, or when this source was just moved. A single
  // odd timestamp is ignored.
  if (packet.discontinuity || (error > 0 && arrivalGap > error / 2) || delay_ > delayBefore ||
      ++outliers_ >= kOutliersBeforeResync) {
    stats_.resyncs++;
    place(packet, at);
    return;
  }
  append(packet, 0, false);
}

void SourceTimeline::place(const CapturePacket& packet, double at)
{
  const bool continued = active_;
  if (!continued) {
    appendSilence(kHalf); // so the filter does not see the audio before the gap
    read_ = static_cast<double>(write_);
  }
  const auto gap = std::llround(at - scheduledEnd());
  uint32_t skip = 0;
  if (gap >= 0) {
    if (continued)
      rampOutTail();
    appendSilence(std::min<uint64_t>(static_cast<uint64_t>(gap), kRingFrames / 4));
  } else {
    uint64_t overlap = static_cast<uint64_t>(-gap);
    const uint64_t cut = std::min(overlap, static_cast<uint64_t>(std::max(0.0, queued())));
    truncate(cut);
    rampOutTail();
    overlap -= cut;
    skip = static_cast<uint32_t>(std::min<uint64_t>(overlap, packet.frames));
    stats_.lateFrames += skip;
  }
  offset_ = 0;
  observations_ = 0;
  outliers_ = 0;
  if (skip < packet.frames) {
    append(packet, skip, true);
    active_ = true;
  }
}

void SourceTimeline::append(const CapturePacket& packet, uint32_t skip, bool cutIn)
{
  const uint32_t frames = packet.frames - skip;
  if (queued() + frames + kTaps * 2 > kRingFrames)
    return;
  if (!packet.samples) {
    appendSilence(frames);
    return;
  }
  const float* in = packet.samples + static_cast<size_t>(skip) * 2;
  const uint64_t slot = write_ & (kRingFrames - 1);
  const uint64_t first = std::min<uint64_t>(frames, kRingFrames - slot);
  std::memcpy(ring_.data() + slot * 2, in, first * 2 * sizeof(float));
  std::memcpy(ring_.data(), in + first * 2, (frames - first) * 2 * sizeof(float));
  if (slot < kTaps || first < frames)
    std::memcpy(ring_.data() + static_cast<size_t>(kRingFrames) * 2, ring_.data(), kTaps * 2 * sizeof(float));

  if (cutIn && audible(in)) {
    const uint64_t ramp = std::min<uint64_t>(kRampFrames, frames);
    for (uint64_t i = 0; i < ramp; i++) {
      const float gain = static_cast<float>(i + 1) / static_cast<float>(ramp + 1);
      storeFrame(write_ + i, in[i * 2] * gain, in[i * 2 + 1] * gain);
    }
  }
  write_ += frames;
  if (std::any_of(in, in + static_cast<size_t>(frames) * 2, [](float value) { return value != 0; }))
    loudEnd_ = write_;
}

void SourceTimeline::appendSilence(uint64_t frames)
{
  for (uint64_t i = 0; i < frames; i++)
    storeFrame(write_ + i, 0, 0);
  write_ += frames;
}

void SourceTimeline::truncate(uint64_t frames)
{
  write_ -= frames;
  loudEnd_ = std::min(loudEnd_, write_);
}

void SourceTimeline::rampOutTail()
{
  const uint64_t ramp = std::min(kRampFrames, static_cast<uint64_t>(std::max(0.0, queued())));
  if (!ramp || !audible(frameAt(write_ - 1)))
    return;
  for (uint64_t i = 0; i < ramp; i++) {
    const float* frame = frameAt(write_ - 1 - i);
    const float gain = static_cast<float>(i + 1) / static_cast<float>(ramp + 1);
    storeFrame(write_ - 1 - i, frame[0] * gain, frame[1] * gain);
  }
}

bool SourceTimeline::read(int64_t firstSample, float* out, int frames)
{
  seek(firstSample);
  next_ += frames;
  if (!active_)
    return false;

  const double seconds = frames / kRate;
  const double wanted = offset_ * (2 * kLoop / kRate) + drift_;
  const double correction = std::clamp(wanted, -kMaxCorrection, kMaxCorrection);
  if (wanted == correction) // do not wind up while the speed is at its limit
    drift_ = std::clamp(drift_ + offset_ * (kLoop * kLoop / kRate) * seconds, -kMaxDrift, kMaxDrift);
  const double step = 1 - correction;
  stats_.correctionPpm = -correction * 1e6;
  stats_.offsetFrames = offset_;

  const bool loud = static_cast<double>(loudEnd_) > read_ - kHalf;
  int available = frames;
  if (queued() < frames * step + kHalf) {
    // Running dry: whatever lies behind the last frame is old ring content.
    for (uint64_t i = 0; i < static_cast<uint64_t>(kTaps); i++)
      storeFrame(write_ + i, 0, 0);
    available = std::clamp(static_cast<int>(queued() / step), 0, frames);
  }
  if (loud && available)
    SincInterpolator::read(ring_.data(), kRingFrames - 1, read_, step, out, static_cast<size_t>(available));
  if (available == frames) {
    read_ += frames * step;
    return loud;
  }

  if (loud && available) {
    if (audible(out + static_cast<size_t>(available - 1) * 2)) {
      const int ramp = std::min<int>(static_cast<int>(kRampFrames), available);
      for (int i = 0; i < ramp; i++) {
        const float gain = static_cast<float>(i + 1) / static_cast<float>(ramp + 1);
        out[(available - 1 - i) * 2] *= gain;
        out[(available - 1 - i) * 2 + 1] *= gain;
      }
    }
    std::fill(out + static_cast<size_t>(available) * 2, out + static_cast<size_t>(frames) * 2, 0.0f);
  }
  read_ = static_cast<double>(write_);
  active_ = false;
  stats_.gaps++;
  return loud && available;
}

} // namespace shard::audio
