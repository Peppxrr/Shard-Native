#include "playback_audio.h"

#include <algorithm>
#include <cmath>

namespace shard::media {

namespace {

// How much sound is ready ahead of the device. Filled in batches, so the thread
// sleeps in between; small enough that a volume change is heard at once.
constexpr int64_t kLowFrames = kAudioRate * 70 / 1000;
constexpr int64_t kHighFrames = kAudioRate * 140 / 1000;
constexpr int kBlockFrames = kAudioRate / 50;
// Volume and mute fade over this time instead of clicking.
constexpr float kGainPerFrame = 1.0f / (kAudioRate * 0.01f);

// One atempo instance handles 0.5 and up well.
std::string speedFilter(double rate)
{
  std::string chain;
  const auto append = [&](double tempo) {
    char text[32];
    snprintf(text, sizeof text, "%satempo=%.6f", chain.empty() ? "" : ",", tempo);
    chain += text;
  };
  if (std::abs(rate - 1) < 1e-6)
    return chain;
  while (rate < 0.5) {
    append(0.5);
    rate /= 0.5;
  }
  append(rate);
  return chain;
}

bool sameSegments(const std::vector<AudioTrackPlan>& a, const std::vector<AudioTrackPlan>& b)
{
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const AudioTrackPlan& x, const AudioTrackPlan& y) {
    return x.streamIndex == y.streamIndex && x.included == y.included && x.segments == y.segments;
  });
}

} // namespace

PlaybackAudio::PlaybackAudio(AudioOutputFactory outputs, Events events) : events_(std::move(events))
{
  AudioOutputEvents device;
  device.render = [this](float* stereo, int frames) { render(stereo, frames); };
  device.clock = [this](int64_t played, int64_t atUs) { heard(played, atUs); };
  device.lost = [this] {
    uint64_t id = 0;
    {
      std::lock_guard lock(queueMutex_);
      id = playingId_;
    }
    events_.lost(id);
  };
  if (outputs)
    output_ = outputs(std::move(device));
  wake_.notify_all();
  worker_ = std::thread([this] { work(); });
}

PlaybackAudio::~PlaybackAudio()
{
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
  }
  wake_.notify_all();
  worker_.join();
  output_.reset();
}

uint64_t PlaybackAudio::prepare(AudioRun run)
{
  std::lock_guard lock(mutex_);
  loop_ = run.loop;
  end_ = run.end;
  next_ = std::move(run);
  active_ = true;
  runRequested_ = false;
  wake_.notify_all();
  return ++requested_;
}

void PlaybackAudio::run(uint64_t id)
{
  std::lock_guard lock(mutex_);
  if (id != requested_ || !active_)
    return;
  runRequested_ = true;
  wake_.notify_all();
}

void PlaybackAudio::halt()
{
  std::lock_guard lock(mutex_);
  if (!active_)
    return;
  active_ = false;
  ++requested_;
  wake_.notify_all();
}

void PlaybackAudio::setGains(std::vector<AudioTrackPlan> tracks)
{
  std::lock_guard lock(mutex_);
  if (mixer_)
    mixer_->setGains(tracks);
  // A run that was not picked up yet must not bring the old volumes back.
  for (AudioTrackPlan& track : next_.tracks) {
    for (const AudioTrackPlan& changed : tracks) {
      if (changed.streamIndex != track.streamIndex)
        continue;
      track.volume = changed.volume;
      track.muted = changed.muted;
    }
  }
}

void PlaybackAudio::setLoop(bool loop, double end)
{
  std::lock_guard lock(mutex_);
  loop_ = loop;
  end_ = end;
  wake_.notify_all();
}

void PlaybackAudio::setVolume(double volume, bool muted)
{
  targetGain_.store(muted || !std::isfinite(volume) ? 0.0f : static_cast<float>(std::clamp(volume, 0.0, 1.0)));
}

double PlaybackAudio::bufferedMs() const
{
  std::lock_guard lock(queueMutex_);
  return static_cast<double>(queued_) * 1000 / kAudioRate;
}

void PlaybackAudio::work()
{
  uint64_t handled = 0;
  bool active = false;
  const auto queueState = [this] {
    std::lock_guard lock(queueMutex_);
    return std::pair(queued_, drained_);
  };
  for (;;) {
    AudioRun run;
    bool changed = false;
    bool start = false;
    {
      std::unique_lock lock(mutex_);
      wake_.wait(lock, [&] {
        if (quit_ || requested_ != handled)
          return true;
        if (!active)
          return false;
        const auto [queued, drained] = queueState();
        // Looping was switched on after the last pass was finished.
        if (drained ? loop_ : queued < kLowFrames)
          return true;
        return runRequested_ && !started_;
      });
      if (quit_)
        break;
      changed = requested_ != handled;
      handled = requested_;
      if (changed) {
        active = active_;
        run = next_;
      }
      start = runRequested_;
    }
    if (changed) {
      if (started_)
        output_->stop();
      started_ = false;
      {
        std::lock_guard lock(queueMutex_);
        queue_.clear();
        played_.clear();
        queued_ = rendered_ = 0;
        nextTime_ = -1;
        drained_ = false;
        timePerFrame_ = run.rate / kAudioRate;
        playingId_ = handled;
      }
      if (!active)
        continue;
      if (!output_ || !begin(run)) {
        active = false;
        if (!output_)
          events_.unavailable(handled, "no audio output");
        continue;
      }
    }
    // In small steps, so a seek does not wait for a full buffer.
    produce();
    const auto [queued, drained] = queueState();
    if (queued < kLowFrames && !drained)
      continue;
    if (start && !started_) {
      std::string error;
      started_ = output_->start(error);
      if (!started_) {
        active = false;
        events_.unavailable(handled, error);
        continue;
      }
    }
    while (active) {
      {
        std::lock_guard lock(mutex_);
        if (quit_ || requested_ != handled)
          break;
      }
      const auto [now, done] = queueState();
      if (now >= kHighFrames || done)
        break;
      produce();
    }
  }
  if (started_)
    output_->stop();
}

bool PlaybackAudio::begin(AudioRun& run)
{
  std::string error;
  current_ = std::move(run);
  if (!mixer_ || openPath_ != current_.path || !sameSegments(openTracks_, current_.tracks)) {
    auto mixer = std::make_shared<AudioMixer>();
    const bool opened = mixer->open(current_.path, current_.tracks, error);
    std::lock_guard lock(mutex_);
    mixer_ = opened ? std::move(mixer) : nullptr;
    openPath_ = current_.path;
    openTracks_ = current_.tracks;
  }
  if (!mixer_) {
    events_.unavailable(playingId_, error);
    return false;
  }
  mixer_->setGains(current_.tracks);
  mixAt_ = current_.from;
  finished_ = false;
  return openFilter();
}

bool PlaybackAudio::openFilter()
{
  std::string chain = mixLimiter(mixer_->trackCount());
  if (const std::string speed = speedFilter(current_.rate); !speed.empty())
    chain += (chain.empty() ? "" : ",") + speed;
  std::string error;
  filterStart_ = mixAt_;
  filterOut_ = 0;
  if (filter_.open(chain, error))
    return true;
  events_.unavailable(playingId_, error);
  return false;
}

// Mixes one block and queues what comes out of the filters.
void PlaybackAudio::produce()
{
  bool loop = false;
  double end = 0;
  {
    std::lock_guard lock(mutex_);
    loop = loop_;
    end = end_;
  }
  if (finished_) {
    if (!loop || !openFilter())
      return;
    finished_ = false;
    std::lock_guard lock(queueMutex_);
    drained_ = false;
  }
  Chunk chunk;
  const double pass = current_.length > 0 ? std::floor((mixAt_ + 0.5 / kAudioRate) / current_.length) : 0;
  const double passStart = pass * current_.length;
  const double stop = loop ? passStart + current_.length : std::min(end, passStart + current_.length);
  const auto at = static_cast<int64_t>(std::llround((mixAt_ - passStart) * kAudioRate));
  const auto left = static_cast<int64_t>(std::llround((stop - mixAt_) * kAudioRate));
  if (left <= 0 && !loop) {
    finished_ = true;
    if (filter_.active()) {
      filter_.finish();
      filter_.pull(chunk.samples);
    }
  } else if (left <= 0) {
    mixAt_ = stop;
    return;
  } else {
    const int frames = static_cast<int>(std::min<int64_t>(kBlockFrames, left));
    block_.resize(static_cast<size_t>(frames) * 2);
    mixer_->mix(at, frames, block_.data());
    if (filter_.active()) {
      filter_.push(block_.data(), frames);
      filter_.pull(chunk.samples);
    } else {
      chunk.samples = block_;
    }
    // A pass rarely ends on a whole sample: start the next one exactly.
    mixAt_ = frames == left ? stop : passStart + static_cast<double>(at + frames) / kAudioRate;
  }
  chunk.time = filterStart_ + static_cast<double>(filterOut_) / kAudioRate * current_.rate;
  filterOut_ += static_cast<int64_t>(chunk.frames());
  std::lock_guard lock(queueMutex_);
  queued_ += static_cast<int64_t>(chunk.frames());
  if (chunk.frames() > 0)
    queue_.push_back(std::move(chunk));
  drained_ = finished_;
}

// On the device's thread: no decoding, no waiting for more than a queue push.
void PlaybackAudio::render(float* stereo, int frames)
{
  bool refill = false;
  {
    std::lock_guard lock(queueMutex_);
    int done = 0;
    while (done < frames && !queue_.empty()) {
      Chunk& chunk = queue_.front();
      const double time = chunk.time + static_cast<double>(chunk.next) * timePerFrame_;
      auto count = static_cast<int64_t>(chunk.frames() - chunk.next);
      // Sound that came too late is left out, so the pictures keep their pace.
      const double late = nextTime_ < 0 ? 0 : (nextTime_ - time) / timePerFrame_;
      if (late >= 1) {
        count = std::min(count, static_cast<int64_t>(late));
      } else {
        count = std::min<int64_t>(count, frames - done);
        const float* from = chunk.samples.data() + chunk.next * 2;
        std::copy(from, from + count * 2, stereo + static_cast<size_t>(done) * 2);
        played_.push_back({rendered_ + done, rendered_ + done + count, time});
        done += static_cast<int>(count);
        nextTime_ = time + static_cast<double>(count) * timePerFrame_;
      }
      chunk.next += static_cast<size_t>(count);
      queued_ -= count;
      if (chunk.next >= chunk.frames())
        queue_.pop_front();
    }
    if (done < frames) {
      std::fill(stereo + static_cast<size_t>(done) * 2, stereo + static_cast<size_t>(frames) * 2, 0.0f);
      if (nextTime_ >= 0) {
        played_.push_back({rendered_ + done, rendered_ + frames, nextTime_});
        nextTime_ += static_cast<double>(frames - done) * timePerFrame_;
      }
    }
    rendered_ += frames;
    while (played_.size() > 64)
      played_.pop_front();
    refill = queued_ < kLowFrames && !drained_;
  }
  const float target = targetGain_.load(std::memory_order_relaxed);
  for (int i = 0; i < frames; i++) {
    gain_ += std::clamp(target - gain_, -kGainPerFrame, kGainPerFrame);
    stereo[i * 2] *= gain_;
    stereo[i * 2 + 1] *= gain_;
  }
  if (refill)
    wake_.notify_all();
}

void PlaybackAudio::heard(int64_t frame, int64_t atUs)
{
  uint64_t id = 0;
  double time = -1;
  {
    std::lock_guard lock(queueMutex_);
    id = playingId_;
    for (const Played& block : played_) {
      if (frame >= block.first && frame < block.end)
        time = block.time + static_cast<double>(frame - block.first) * timePerFrame_;
    }
  }
  if (frame > 0 && time >= 0)
    events_.clock(id, time, atUs);
}

} // namespace shard::media
