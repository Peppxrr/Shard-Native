#include "audio_track.h"

#include "audio_mixer.h"

#include <algorithm>
#include <cmath>

namespace shard::exporter {

using media::kAudioRate;

AudioTrack::~AudioTrack()
{
  {
    std::lock_guard lock(mutex_);
    stop_ = true;
  }
  if (thread_.joinable())
    thread_.join();
}

bool AudioTrack::open(const std::string& path, const std::vector<media::AudioTrackPlan>& tracks, double start,
                      double duration, std::string& error)
{
  const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
  encoder_.reset(codec ? avcodec_alloc_context3(codec) : nullptr);
  if (!encoder_) {
    error = "No AAC encoder";
    return false;
  }
  encoder_->sample_rate = kAudioRate;
  encoder_->sample_fmt = AV_SAMPLE_FMT_FLTP;
  av_channel_layout_default(&encoder_->ch_layout, 2);
  encoder_->bit_rate = kAudioKbps * 1000;
  encoder_->time_base = {1, kAudioRate};
  encoder_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  if (const int result = avcodec_open2(encoder_.get(), codec, nullptr); result < 0) {
    error = "Could not start the AAC encoder: " + ff::errorText(result);
    return false;
  }
  thread_ = std::thread([this, path, tracks, first = static_cast<int64_t>(std::llround(start * kAudioRate)),
                         count = static_cast<int64_t>(std::llround(duration * kAudioRate))] {
    run(path, tracks, first, count);
    std::lock_guard lock(mutex_);
    ended_ = true;
    wake_.notify_all();
  });
  return true;
}

void AudioTrack::run(std::string path, std::vector<media::AudioTrackPlan> tracks, int64_t first, int64_t count)
{
  const auto fail = [&](const std::string& reason) {
    std::lock_guard lock(mutex_);
    error_ = reason;
  };
  std::string error;
  media::AudioMixer mixer;
  media::AudioFilter limiter;
  if (!mixer.open(path, tracks, error) || !limiter.open(media::mixLimiter(mixer.trackCount()), error))
    return fail(error);
  const int frameSize = encoder_->frame_size;
  std::vector<float> mixed(static_cast<size_t>(frameSize) * 2);
  std::vector<float> ready; // limited, not encoded yet
  int64_t encoded = 0;
  int64_t taken = 0;
  while (encoded < count) {
    {
      std::lock_guard lock(mutex_);
      if (stop_)
        return;
    }
    if (taken < count) {
      const int frames = static_cast<int>(std::min<int64_t>(frameSize, count - taken));
      mixer.mix(first + taken, frames, mixed.data());
      taken += frames;
      if (limiter.active()) {
        if (!limiter.push(mixed.data(), frames) || (taken == count && !limiter.finish()) || !limiter.pull(ready))
          return fail("The audio mix failed");
      } else {
        ready.insert(ready.end(), mixed.begin(), mixed.begin() + static_cast<ptrdiff_t>(frames) * 2);
      }
    } else {
      // The limiter may hold back a few samples more than it got.
      ready.resize(std::max(ready.size(), static_cast<size_t>(count - encoded) * 2), 0.0f);
    }
    size_t used = 0;
    while (encoded < count) {
      const int frames = static_cast<int>(std::min<int64_t>(frameSize, count - encoded));
      if (ready.size() - used < static_cast<size_t>(frames) * 2)
        break;
      ff::FramePtr frame = ff::makeFrame();
      frame->format = AV_SAMPLE_FMT_FLTP;
      frame->sample_rate = kAudioRate;
      frame->nb_samples = frames;
      frame->pts = encoded;
      av_channel_layout_default(&frame->ch_layout, 2);
      if (av_frame_get_buffer(frame.get(), 0) < 0)
        return fail("Out of memory");
      auto* left = reinterpret_cast<float*>(frame->data[0]);
      auto* right = reinterpret_cast<float*>(frame->data[1]);
      for (int i = 0; i < frames; i++) {
        left[i] = ready[used + static_cast<size_t>(i) * 2];
        right[i] = ready[used + static_cast<size_t>(i) * 2 + 1];
      }
      used += static_cast<size_t>(frames) * 2;
      encoded += frames;
      if (const int result = avcodec_send_frame(encoder_.get(), frame.get()); result < 0)
        return fail("The AAC encoder failed: " + ff::errorText(result));
      if (!drain())
        return fail("The AAC encoder failed");
    }
    ready.erase(ready.begin(), ready.begin() + static_cast<ptrdiff_t>(used));
  }
  avcodec_send_frame(encoder_.get(), nullptr);
  if (!drain())
    fail("The AAC encoder failed");
}

bool AudioTrack::drain()
{
  for (;;) {
    ff::PacketPtr packet = ff::makePacket();
    const int result = avcodec_receive_packet(encoder_.get(), packet.get());
    if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
      return true;
    if (result < 0)
      return false;
    std::lock_guard lock(mutex_);
    packets_.push_back(std::move(packet));
    wake_.notify_all();
  }
}

const AVPacket* AudioTrack::packet(size_t index)
{
  std::unique_lock lock(mutex_);
  wake_.wait(lock, [&] { return index < packets_.size() || ended_; });
  return index < packets_.size() ? packets_[index].get() : nullptr;
}

std::string AudioTrack::error()
{
  std::lock_guard lock(mutex_);
  return error_;
}

} // namespace shard::exporter
