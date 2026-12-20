#include "encode/encode_hub.h"

#include "app.h"
#include "audio/audio_engine.h"
#include "audio_isolation.h"
#include "encode/video_encoder.h"
#include "log.h"
#include "media/clock.h"
#include "shard/policy/replay_policy.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

namespace shard {

namespace {

constexpr int kAudioBitrateKbps = 160;
static_assert(kMaxAudioRows == policy::kMaxAudioSources, "Settings offers as many sources as there are tracks");

} // namespace

struct EncodeHub::Impl {
  App& app;
  audio::AudioEngine& audio;
  Config& config;
  EncoderManager& encoders;

  struct Sink {
    PacketSink* sink = nullptr;
    // Video waits for the first keyframe after attach(). Written by attach()
    // and the video thread only.
    std::atomic<bool> needsKeyframe{true};
    explicit Sink(PacketSink* target) : sink(target) {}
  };

  // Starting, stopping and the session objects. Taken before sinksMutex.
  mutable std::mutex sessionMutex;
  std::unique_ptr<VideoEncoder> video;
  std::vector<std::unique_ptr<audio::AacTrackEncoder>> tracks;
  int audioSink = -1;
  MediaFormat format;
  EncoderPath path;
  std::function<void(const EncoderPath&)> listener;

  // Shared while a packet is delivered, exclusive to change the list, so
  // detach() returns only after the last callback has finished.
  std::shared_mutex sinksMutex;
  std::vector<std::unique_ptr<Sink>> sinks;
  bool failed = false;
  std::string failure;

  std::atomic<bool> running{false};

  // Media times everything before which has been delivered. Later video packets
  // have pts >= dts >= the last dts.
  std::atomic<int64_t> videoDeliveredUs{INT64_MIN};
  std::atomic<int64_t> audioDeliveredUs{INT64_MIN};

  void deliverVideo(const EncodedPacket& packet)
  {
    std::shared_lock<std::shared_mutex> lock(sinksMutex);
    for (const auto& entry : sinks) {
      if (entry->needsKeyframe.load(std::memory_order_relaxed)) {
        if (!packet.keyframe)
          continue;
        entry->needsKeyframe.store(false, std::memory_order_relaxed);
      }
      entry->sink->onPacket(packet);
    }
    videoDeliveredUs.store(packet.dtsUs);
  }

  void deliverAudio(const audio::MixBlock& block)
  {
    // Track layout changes restart the session, so a live change to fewer rows
    // only leaves the last tracks without data until then.
    for (size_t track = 0; track < tracks.size() && static_cast<int>(track) < block.mixCount; ++track)
      tracks[track]->encode(block, [this](const EncodedPacket& packet) {
        std::shared_lock<std::shared_mutex> lock(sinksMutex);
        for (const auto& entry : sinks)
          entry->sink->onPacket(packet);
        audioDeliveredUs.store(packet.dtsUs);
      });
  }

  void fail(const std::string& message)
  {
    std::unique_lock<std::shared_mutex> lock(sinksMutex);
    if (failed)
      return;
    failed = true;
    failure = message;
    for (const auto& entry : sinks)
      entry->sink->onSessionFailed(message);
  }

  bool startSession(std::string& error)
  {
    const auto video = app.pipeline().format();
    gpu::Device* device = app.device();
    if (!device || app.graphicsLost()) {
      error = "the graphics device is not available";
      return false;
    }
    VideoEncodeSettings settings;
    settings.width = static_cast<int>(video.output.width);
    settings.height = static_cast<int>(video.output.height);
    settings.fps = video.fps;
    settings.bitrateKbps = encoders.effectiveBitrateKbps();
    const VideoSettings chosenVideo = config.read(&Config::video);
    settings.x264Preset = chosenVideo.x264Preset;

    const std::string& requested = chosenVideo.encoder;
    const auto candidates = encoders.videoEncoderCandidates(requested, settings.width, settings.height);
    const int64_t openStart = mediaNowUs();
    std::unique_ptr<VideoEncoder> encoder;
    const EncoderCatalogEntry* chosen = nullptr;
    for (const auto& id : candidates) {
      const EncoderCatalogEntry* entry = findEncoder(id);
      std::string reason;
      if (entry && (encoder = VideoEncoder::open(*device, *entry, settings, reason))) {
        chosen = entry;
        break;
      }
      logFormat("[encoder][warn] %s could not start: %s", id.c_str(), reason.c_str());
      if (error.empty())
        error = reason;
    }
    if (!encoder) {
      if (error.empty())
        error = "no video encoder is available";
      return false;
    }
    error.clear();

    std::vector<std::unique_ptr<audio::AacTrackEncoder>> audioTracks;
    // The names of the tracks and what plays on them come from the same rows.
    const auto rows = config.read(&Config::audioSources);
    audio.setSources(rows);
    const auto titles = audioTrackTitles(rows);
    for (size_t i = 0; i < titles.size(); ++i) {
      auto track = audio::AacTrackEncoder::create(static_cast<int>(i), titles[i], kAudioBitrateKbps, error);
      if (!track)
        return false;
      audioTracks.push_back(std::move(track));
    }

    format = {};
    format.video = encoder->stream();
    for (const auto& track : audioTracks)
      format.audio.push_back(track->stream());

    path = {};
    path.encoderId = chosen->id;
    path.hardware = chosen->hardware;
    path.zeroCopy = encoder->zeroCopy();
    path.scaled = !(video.canvas == video.output);
    const bool asked = requested.empty() || requested == "auto" ? chosen->hardware : requested == chosen->id;
    path.fellBack = !asked || (chosen->hardware && !path.zeroCopy);
    if (!chosen->hardware)
      path.reason = "encoder_reads_system_memory";
    else if (!path.zeroCopy)
      path.reason = "encoder_fell_back_to_system_memory";
    path.settings = encoder->settings();

    {
      std::unique_lock<std::shared_mutex> lock(sinksMutex);
      failed = false;
      failure.clear();
    }
    videoDeliveredUs.store(INT64_MIN);
    audioDeliveredUs.store(audioTracks.empty() ? INT64_MAX : INT64_MIN);
    tracks = std::move(audioTracks);
    this->video = std::move(encoder);
    this->video->start([this](const EncodedPacket& packet) { deliverVideo(packet); },
                       [this](const std::string& message) { fail(message); });
    audioSink = audio.addSink([this](const audio::MixBlock& block) { deliverAudio(block); });
    app.pipeline().setConsumer(this->video.get());
    running.store(true);
    logFormat("[encoder][info] session started encoder=%s size=%dx%d fps=%d bitrate_kbps=%d audio_tracks=%zu open_ms=%lld",
              chosen->id, settings.width, settings.height, settings.fps, settings.bitrateKbps, tracks.size(),
              static_cast<long long>((mediaNowUs() - openStart) / 1000));
    return true;
  }

  void stopSession()
  {
    if (!video)
      return;
    app.pipeline().setConsumer(nullptr);
    video->stop();
    video.reset();
    audio.removeSink(audioSink);
    audioSink = -1;
    tracks.clear();
    path = {};
    running.store(false);
    logLine("[encoder][info] session stopped");
  }
};

EncodeHub::EncodeHub(App& app, audio::AudioEngine& audio, Config& config, EncoderManager& encoders)
    : impl_(new Impl{app, audio, config, encoders})
{
}

EncodeHub::~EncodeHub()
{
  std::lock_guard<std::mutex> lock(impl_->sessionMutex);
  impl_->stopSession();
}

bool EncodeHub::attach(PacketSink& sink, MediaFormat& format, std::string& error)
{
  std::lock_guard<std::mutex> session(impl_->sessionMutex);
  bool dead = false;
  {
    // A session that failed before anyone attached has no sink whose detach()
    // would end it.
    std::shared_lock<std::shared_mutex> lock(impl_->sinksMutex);
    dead = impl_->failed && impl_->sinks.empty();
  }
  if (dead)
    impl_->stopSession();
  bool started = false;
  if (!impl_->video) {
    if (!impl_->startSession(error))
      return false;
    started = true;
  }
  {
    std::unique_lock<std::shared_mutex> lock(impl_->sinksMutex);
    if (impl_->failed) {
      error = impl_->failure;
      return false;
    }
    const auto same = [&](const auto& entry) { return entry->sink == &sink; };
    if (std::none_of(impl_->sinks.begin(), impl_->sinks.end(), same))
      impl_->sinks.push_back(std::make_unique<Impl::Sink>(&sink));
  }
  format = impl_->format;
  // Also after a fresh start: its first packets may already have passed.
  impl_->video->requestKeyframe();
  if (started && impl_->listener)
    impl_->listener(impl_->path);
  return true;
}

void EncodeHub::detach(PacketSink& sink)
{
  std::lock_guard<std::mutex> session(impl_->sessionMutex);
  bool last = false;
  {
    std::unique_lock<std::shared_mutex> lock(impl_->sinksMutex);
    auto& sinks = impl_->sinks;
    const auto it = std::find_if(sinks.begin(), sinks.end(), [&](const auto& entry) { return entry->sink == &sink; });
    if (it == sinks.end())
      return;
    sinks.erase(it);
    last = sinks.empty();
  }
  if (last)
    impl_->stopSession();
}

bool EncodeHub::waitDelivered(int64_t mediaUs, int timeoutMs)
{
  const int64_t deadline = mediaNowUs() + static_cast<int64_t>(timeoutMs) * 1000;
  while (impl_->running.load()) {
    if (impl_->videoDeliveredUs.load() >= mediaUs && impl_->audioDeliveredUs.load() >= mediaUs)
      return true;
    {
      std::shared_lock<std::shared_mutex> lock(impl_->sinksMutex);
      if (impl_->failed)
        return false;
    }
    if (mediaNowUs() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

bool EncodeHub::running() const { return impl_->running.load(); }

std::optional<EncoderPath> EncodeHub::path() const
{
  std::lock_guard<std::mutex> lock(impl_->sessionMutex);
  if (!impl_->video)
    return std::nullopt;
  return impl_->path;
}

void EncodeHub::setSessionListener(std::function<void(const EncoderPath&)> listener)
{
  std::lock_guard<std::mutex> lock(impl_->sessionMutex);
  impl_->listener = std::move(listener);
}

} // namespace shard
