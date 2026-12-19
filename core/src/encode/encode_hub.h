// The one running encode session: video frames from VideoPipeline and mixes
// from AudioEngine, fanned out to the replay ring and recorder.
//
// The session runs only while a sink is attached. Video and audio are
// independent: neither waits for the other, and both stamp packets on the media
// clock, so the muxer aligns them.
#pragma once

#include "encode/encoders.h"
#include "media/packet_source.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace shard {

class App;
namespace audio {
class AudioEngine;
}

// How frames reach the running video encoder (PerfSession.encoders).
struct EncoderPath {
  std::string encoderId;
  bool hardware = false;
  bool zeroCopy = false; // frames never leave the GPU
  bool scaled = false;   // the compositor rescales the canvas
  bool fellBack = false; // not the encoder the setting asked for, or fed through system memory
  std::string reason;    // why zero-copy is off
  nlohmann::json settings;
};

class EncodeHub final : public PacketSource {
public:
  EncodeHub(App& app, audio::AudioEngine& audio, Config& config, EncoderManager& encoders);
  ~EncodeHub() override;

  bool attach(PacketSink& sink, MediaFormat& format, std::string& error) override;
  void detach(PacketSink& sink) override;
  bool waitDelivered(int64_t mediaUs, int timeoutMs) override;

  bool running() const;
  // Empty while no session runs.
  std::optional<EncoderPath> path() const;
  // Called on the attaching thread after a session started.
  void setSessionListener(std::function<void(const EncoderPath&)> listener);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace shard
