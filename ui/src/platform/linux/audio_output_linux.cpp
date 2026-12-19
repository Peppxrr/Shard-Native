// PulseAudio's simple API, which PipeWire serves too. Loaded at run time: a
// system without it only loses the clip sound.
#include "platform/audio_output.h"

#include "platform/threads.h"

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <thread>

namespace shard::ui::platform {

namespace {

// From pulse/simple.h, pulse/sample.h and pulse/def.h (stable since 0.9.8).
struct SampleSpec {
  int format; // pa_sample_format_t
  uint32_t rate;
  uint8_t channels;
};
struct BufferAttr {
  uint32_t maxlength, tlength, prebuf, minreq, fragsize;
};
constexpr int kFloat32LE = 5; // PA_SAMPLE_FLOAT32LE
constexpr int kPlayback = 1;  // PA_STREAM_PLAYBACK

struct PulseApi {
  void* (*open)(const char* server, const char* name, int direction, const char* device, const char* streamName,
                const SampleSpec* spec, const void* channelMap, const BufferAttr* attributes, int* error) = nullptr;
  int (*write)(void* stream, const void* data, size_t bytes, int* error) = nullptr;
  int (*drain)(void* stream, int* error) = nullptr;
  int (*flush)(void* stream, int* error) = nullptr;
  void (*close)(void* stream) = nullptr;

  static const PulseApi& get()
  {
    static const PulseApi api = [] {
      PulseApi out;
      if (void* library = dlopen("libpulse-simple.so.0", RTLD_NOW | RTLD_LOCAL)) {
        const auto load = [&](auto& function, const char* name) {
          function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name));
        };
        load(out.open, "pa_simple_new");
        load(out.write, "pa_simple_write");
        load(out.drain, "pa_simple_drain");
        load(out.flush, "pa_simple_flush");
        load(out.close, "pa_simple_free");
      }
      return out;
    }();
    return api;
  }
  bool usable() const { return open && write && drain && flush && close; }
};

class PulseOutput final : public AudioOutput {
public:
  ~PulseOutput() override { stop(); }

  bool play(SoundData sound, float gain, std::string& error) override
  {
    stop();
    const PulseApi& api = PulseApi::get();
    if (!api.usable()) {
      error = "PulseAudio or PipeWire's PulseAudio service is needed to play sounds";
      return false;
    }
    const SampleSpec spec{kFloat32LE, 48000, 2};
    BufferAttr attributes{UINT32_MAX, kChunk * 2 * sizeof(float), UINT32_MAX, UINT32_MAX, UINT32_MAX};
    int code = 0;
    void* stream = api.open(nullptr, "Shard", kPlayback, nullptr, "Clip sound", &spec, nullptr, &attributes, &code);
    if (!stream) {
      error = "The audio output cannot be opened";
      return false;
    }
    stopping_ = false;
    playing_ = true;
    thread_ = std::thread([this, &api, stream, sound = std::move(sound), gain] {
      setThreadName("clip sound");
      std::vector<float> chunk;
      int ignored = 0;
      for (size_t at = 0; at < sound->size() && !stopping_; at += chunk.size()) {
        chunk.assign(sound->begin() + static_cast<ptrdiff_t>(at),
                     sound->begin() + static_cast<ptrdiff_t>(std::min(at + kChunk, sound->size())));
        for (float& sample : chunk)
          sample *= gain;
        if (api.write(stream, chunk.data(), chunk.size() * sizeof(float), &ignored) < 0)
          break;
      }
      if (stopping_)
        api.flush(stream, &ignored);
      else
        api.drain(stream, &ignored);
      api.close(stream);
      playing_ = false;
    });
    return true;
  }

  void stop() override
  {
    stopping_ = true;
    if (thread_.joinable())
      thread_.join();
  }

  bool playing() const override { return playing_; }

private:
  static constexpr uint32_t kChunk = 48000 / 50 * 2; // 20 ms, in samples

  std::atomic<bool> stopping_{false};
  std::atomic<bool> playing_{false};
  std::thread thread_;
};

} // namespace

std::unique_ptr<AudioOutput> createAudioOutput()
{
  return std::make_unique<PulseOutput>();
}

} // namespace shard::ui::platform
