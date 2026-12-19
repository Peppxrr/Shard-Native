// PipeWire playback. The session manager moves the stream when the default
// device changes, so only a lost connection has to be handled here.
#include "audio_output.h"

#include "ff.h"

#ifdef SHARD_HAS_PIPEWIRE

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/result.h>

#include <algorithm>
#include <mutex>

namespace shard::media {

namespace {

constexpr int kRate = 48000;

class PipeWireOutput final : public AudioOutput {
public:
  explicit PipeWireOutput(AudioOutputEvents events) : events_(std::move(events))
  {
    static std::once_flag once;
    std::call_once(once, [] { pw_init(nullptr, nullptr); });
  }
  ~PipeWireOutput() override { stop(); }

  bool start(std::string& error) override
  {
    stop();
    loop_ = pw_thread_loop_new("shard-playback", nullptr);
    if (!loop_ || pw_thread_loop_start(loop_) < 0) {
      error = "Could not start PipeWire";
      stop();
      return false;
    }
    pw_thread_loop_lock(loop_);
    stream_ = pw_stream_new_simple(
        pw_thread_loop_get_loop(loop_), "Shard playback",
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Movie",
                          PW_KEY_NODE_LATENCY, "960/48000", nullptr),
        &streamEvents(), this);
    bool connected = false;
    if (stream_) {
      uint8_t buffer[1024];
      spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof buffer);
      spa_audio_info_raw info = SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .rate = kRate, .channels = 2,
                                                        .position = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR});
      const spa_pod* params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
      queued_ = 0;
      lost_ = false;
      connected = pw_stream_connect(stream_, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                                    static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT |
                                                                 PW_STREAM_FLAG_MAP_BUFFERS),
                                    params, 1) >= 0;
    }
    pw_thread_loop_unlock(loop_);
    if (!connected) {
      error = "Could not open a PipeWire stream";
      stop();
    }
    return connected;
  }

  void stop() override
  {
    if (!loop_)
      return;
    pw_thread_loop_lock(loop_);
    if (stream_)
      pw_stream_destroy(stream_);
    stream_ = nullptr;
    pw_thread_loop_unlock(loop_);
    pw_thread_loop_stop(loop_);
    pw_thread_loop_destroy(loop_);
    loop_ = nullptr;
  }

private:
  static const pw_stream_events& streamEvents()
  {
    static const pw_stream_events events = [] {
      pw_stream_events e{};
      e.version = PW_VERSION_STREAM_EVENTS;
      e.process = [](void* self) { static_cast<PipeWireOutput*>(self)->process(); };
      e.state_changed = [](void* self, pw_stream_state, pw_stream_state now, const char* message) {
        static_cast<PipeWireOutput*>(self)->stateChanged(now, message);
      };
      return e;
    }();
    return events;
  }

  void stateChanged(pw_stream_state state, const char* message)
  {
    if (state != PW_STREAM_STATE_ERROR || lost_)
      return;
    lost_ = true;
    ff::log(std::string("[media] PipeWire stream failed: ") + (message ? message : "unknown error"));
    events_.lost();
  }

  void process()
  {
    pw_buffer* buffer = pw_stream_dequeue_buffer(stream_);
    if (!buffer)
      return;
    spa_data& data = buffer->buffer->datas[0];
    if (data.data) {
      const uint32_t stride = 2 * sizeof(float);
      uint32_t frames = data.maxsize / stride;
      if (buffer->requested)
        frames = std::min<uint32_t>(frames, static_cast<uint32_t>(buffer->requested));
      events_.render(static_cast<float*>(data.data), static_cast<int>(frames));
      data.chunk->offset = 0;
      data.chunk->stride = static_cast<int32_t>(stride);
      data.chunk->size = frames * stride;
      queued_ += frames;
    }
    pw_stream_queue_buffer(stream_, buffer);

    pw_time time{};
    if (pw_stream_get_time_n(stream_, &time, sizeof time) == 0 && time.rate.denom) {
      // Heard so far: everything queued, less what is still on its way.
      const double delay = static_cast<double>(time.delay) * time.rate.num / time.rate.denom * kRate +
                           static_cast<double>(time.queued + time.buffered);
      const auto played = static_cast<int64_t>(std::max(0.0, static_cast<double>(queued_) - delay));
      events_.clock(played, time.now / 1000); // CLOCK_MONOTONIC, like steady_clock
    }
  }

  AudioOutputEvents events_;
  pw_thread_loop* loop_ = nullptr;
  pw_stream* stream_ = nullptr;
  int64_t queued_ = 0;
  bool lost_ = false;
};

} // namespace

std::unique_ptr<AudioOutput> createAudioOutput(AudioOutputEvents events)
{
  return std::make_unique<PipeWireOutput>(std::move(events));
}

} // namespace shard::media

#else

namespace shard::media {

std::unique_ptr<AudioOutput> createAudioOutput(AudioOutputEvents) { return nullptr; }

} // namespace shard::media

#endif
