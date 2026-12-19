// One video encode session: NV12 surfaces in on the render thread, packets out
// on the encoder thread.
#pragma once

#include "compositor/video_pipeline.h"
#include "encode/encoder_catalog.h"
#include "gpu/device.h"
#include "media/packet.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace shard {

struct VideoEncodeSettings {
  int width = 0;
  int height = 0;
  int fps = 60;
  int bitrateKbps = 8000;
  std::string x264Preset = "veryfast";
};

class VideoEncoder final : public FrameConsumer {
public:
  using PacketHandler = std::function<void(const EncodedPacket&)>;
  using FailureHandler = std::function<void(const std::string&)>;

  static std::unique_ptr<VideoEncoder> open(gpu::Device& device, const EncoderCatalogEntry& entry,
                                            const VideoEncodeSettings& settings, std::string& error);
  // Whether open() can work here, by opening a small session. `reason` stays
  // empty when the hardware is simply another vendor's.
  static bool probe(gpu::Device* device, const EncoderCatalogEntry& entry, std::string& reason);

  ~VideoEncoder() override;

  const VideoStreamInfo& stream() const { return stream_; }
  // True when frames never leave the GPU.
  bool zeroCopy() const { return zeroCopy_; }
  // Applied encoder options, for diagnostics.
  const nlohmann::json& settings() const { return settingsJson_; }

  // Both handlers run on the encoder thread. Packets have strictly increasing
  // dts and dts <= pts, also across gaps left by dropped frames.
  void start(PacketHandler onPacket, FailureHandler onFailure);
  // Detach from the pipeline first. Frames still queued are dropped.
  void stop();
  // The next frame becomes a keyframe. Any thread.
  void requestKeyframe() { keyframeWanted_.store(true); }

  bool acquireSurface(RenderTarget& target) override;
  void surfaceDrawn() override;
  void submitSurface(int64_t tick) override;

private:
  struct Codec;

  VideoEncoder() = default;
  void run();
  bool encode(void* frame, int64_t tick, std::string& error);
  bool deliver(std::string& error);

  VideoStreamInfo stream_;
  nlohmann::json settingsJson_;
  bool zeroCopy_ = false;
  std::unique_ptr<Codec> codec_;

  PacketHandler onPacket_;
  FailureHandler onFailure_;
  std::thread thread_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> failed_{false};
  std::atomic<bool> keyframeWanted_{false};

  // Encoder thread only.
  std::deque<int64_t> inputTicks_; // sent, not yet used as a dts
  int64_t firstTick_ = 0;
  int64_t lastKeyTick_ = 0;
  int64_t lastDts_ = 0;
  int64_t packets_ = 0;
  int64_t framesSent_ = 0;
};

} // namespace shard
