#include "audio/mixer.h"

#include <algorithm>
#include <cmath>

namespace shard::audio {

namespace {

constexpr int64_t kMaxCatchUpUs = 5'000'000;
constexpr size_t kBlockFloats = static_cast<size_t>(kBlockFrames) * kChannels;

// libobs treats a volume this close to 0 or 1 as exactly that.
float normalizedGain(float gain)
{
  if (!std::isfinite(gain) || std::abs(gain) < 0.0001f)
    return 0;
  return std::abs(gain - 1) < 0.0001f ? 1 : gain;
}

void addScaled(float* out, const float* in, float from, float to)
{
  if (from == 1 && to == 1) {
    for (size_t i = 0; i < kBlockFloats; i++)
      out[i] += in[i];
  } else if (from == to) {
    for (size_t i = 0; i < kBlockFloats; i++)
      out[i] += in[i] * to;
  } else {
    const float step = (to - from) / kBlockFrames;
    for (int i = 0; i < kBlockFrames; i++) {
      const float gain = from + step * static_cast<float>(i + 1);
      out[i * 2] += in[i * 2] * gain;
      out[i * 2 + 1] += in[i * 2 + 1] * gain;
    }
  }
}

} // namespace

Mixer::Mixer()
  : empty_(std::make_shared<MixGraph>()), graph_(empty_), scratch_(kBlockFloats), mixes_(kBlockFloats * kMaxMixes) {}

void Mixer::start(int64_t nowUs)
{
  // Blocks lie on multiples of their size, so every run shares one grid.
  const int64_t now = std::llround(static_cast<double>(nowUs) * kSampleRate / 1e6);
  next_ = now / kBlockFrames * kBlockFrames;
}

int64_t Mixer::nextDueUs() const
{
  return (next_ + kBlockFrames + kMixLatencyFrames) * 1000 / (kSampleRate / 1000);
}

int64_t Mixer::skipAfterPause(int64_t nowUs)
{
  if (nowUs - nextDueUs() < kMaxCatchUpUs)
    return 0;
  const int64_t before = next_;
  start(nowUs);
  return (next_ - before) / kBlockFrames;
}

void Mixer::setGraph(std::shared_ptr<const MixGraph> graph)
{
  previous_ = std::move(graph_);
  graph_ = std::move(graph);
}

void Mixer::clear()
{
  previous_.reset();
  graph_ = empty_;
}

void Mixer::mixInput(const MixInput& input, uint32_t mixes, float gain)
{
  SourceNode& node = *input.node;
  SourceTimeline& timeline = node.timeline;
  timeline.seek(next_);
  CapturePacket packet;
  while (node.feed.front(packet) && timeline.wants(packet)) {
    timeline.push(packet);
    node.feed.pop();
  }
  const bool sounds = timeline.read(next_, scratch_.data(), kBlockFrames);

  const auto& stats = timeline.stats();
  node.correctionPpm.store(static_cast<float>(stats.correctionPpm), std::memory_order_relaxed);
  node.offsetMs.store(static_cast<float>(stats.offsetFrames / 48), std::memory_order_relaxed);
  node.delayMs.store(static_cast<float>(stats.delayFrames / 48), std::memory_order_relaxed);
  node.arrivalTimed.store(stats.arrivalTimed, std::memory_order_relaxed);
  node.gaps.store(stats.gaps, std::memory_order_relaxed);
  node.resyncs.store(stats.resyncs, std::memory_order_relaxed);
  node.lateFrames.store(stats.lateFrames, std::memory_order_relaxed);

  const float to = normalizedGain(gain);
  const float from = node.appliedGain < 0 ? to : node.appliedGain;
  node.appliedGain = to;
  if (!sounds || (from == 0 && to == 0))
    return;
  for (int mix = 0; mix < kMaxMixes; mix++) {
    if (!(mixes & (1u << mix)))
      continue;
    float* out = mixes_.data() + static_cast<size_t>(mix) * kBlockFloats;
    if (!(written_ & (1u << mix)))
      std::fill_n(out, kBlockFloats, 0.0f);
    written_ |= 1u << mix;
    addScaled(out, scratch_.data(), from, to);
  }
}

const MixBlock& Mixer::render()
{
  written_ = 0;
  for (const MixInput& input : graph_->inputs)
    mixInput(input, input.mixes, input.gain);
  if (previous_) {
    for (const MixInput& input : previous_->inputs) {
      const bool kept = std::any_of(graph_->inputs.begin(), graph_->inputs.end(),
                                    [&](const MixInput& other) { return other.node == input.node; });
      if (!kept)
        mixInput(input, input.mixes, 0);
    }
    previous_.reset();
  }

  block_.firstSample = next_;
  block_.mixCount = std::clamp(graph_->mixCount, 1, kMaxMixes);
  for (int mix = 0; mix < kMaxMixes; mix++) {
    float* out = mixes_.data() + static_cast<size_t>(mix) * kBlockFloats;
    if (written_ & (1u << mix)) {
      for (size_t i = 0; i < kBlockFloats; i++) {
        const float value = out[i];
        out[i] = value == value ? std::min(std::max(value, -1.0f), 1.0f) : 0.0f;
      }
    } else {
      std::fill_n(out, kBlockFloats, 0.0f);
    }
    block_.mixes[mix] = mix < block_.mixCount ? out : nullptr;
  }
  next_ += kBlockFrames;
  return block_;
}

} // namespace shard::audio
