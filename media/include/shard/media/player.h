// Hardware-decoded playback of a TimelinePlan.
#pragma once

#include "shard/media/types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace shard::media {

// The UI renderer's device. Decoding happens on this device so a decoded frame
// is sampled directly, without a copy.
struct GpuContext {
  void* d3d11Device = nullptr; // Windows: ID3D11Device*, multithread-protected
  void* eglDisplay = nullptr;  // Linux: EGLDisplay (VAAPI DMA-BUF import)
  // Null device: decode to system memory (tests, headless).
};

enum class FrameFormat : uint8_t { None, Nv12, P010, Bgra };
enum class FrameMatrix : uint8_t { Bt601, Bt709, Bt2020 };
enum class FrameTransfer : uint8_t { Sdr, Pq, Hlg };

// One decoded picture. `hold` keeps the decoder surface alive; drop the frame
// soon after presenting newer ones so the decoder pool does not run dry.
struct VideoFrame {
  uint64_t serial = 0; // changes with every new picture
  double timelineSec = 0;
  bool blank = false; // timeline gap: draw black
  int width = 0;      // visible size
  int height = 0;
  FrameFormat format = FrameFormat::None;
  FrameMatrix matrix = FrameMatrix::Bt709;
  FrameTransfer transfer = FrameTransfer::Sdr;
  bool fullRange = false;
  void* texture = nullptr; // Windows: ID3D11Texture2D*
  uint32_t arraySlice = 0;
  int dmabufFd[2] = {-1, -1}; // Linux: one per plane
  uint32_t dmabufOffset[2] = {}, dmabufPitch[2] = {};
  uint64_t dmabufModifier = 0;
  const uint8_t* planes[2] = {}; // software fallback
  int strides[2] = {};
  std::shared_ptr<void> hold;
};

enum class PlayerState : uint8_t { Empty, Loading, Ready, Error };

struct PlaybackStats {
  std::string decoder; // "h264 d3d11va" | "h264 software"
  bool hardware = false;
  uint64_t framesDecoded = 0, framesPresented = 0, framesDropped = 0;
  double lastSeekMs = 0; // request to first exact frame
  double audioBufferedMs = 0;
};

// All methods are called from the UI thread and return immediately; work runs
// on the player's own threads.
class Player {
public:
  static std::unique_ptr<Player> create(const GpuContext& gpu);
  virtual ~Player() = default;

  virtual void open(const std::string& path) = 0;
  virtual void close() = 0;
  virtual PlayerState state() const = 0;
  virtual std::string error() const = 0;
  virtual MediaInfo info() const = 0; // valid once Ready

  // Replace the edit. Keeps the current timeline position and play state.
  virtual void setPlan(const TimelinePlan& plan) = 0;

  virtual void play() = 0;
  virtual void pause() = 0;
  virtual bool playing() const = 0;
  virtual void setLoop(bool loop) = 0;
  // Frame-accurate. Repeated calls while scrubbing coalesce to the newest.
  virtual void seek(double timelineSec) = 0;
  // Show the neighbouring frame (frame stepping while paused).
  virtual void step(int frames) = 0;
  virtual double position() const = 0;
  virtual bool ended() const = 0;

  virtual void setRate(double rate) = 0;     // 0.25..2, pitch preserved
  virtual void setVolume(double volume) = 0; // 0..1
  virtual void setMuted(bool muted) = 0;

  // Frame due now. False when there is none yet (keep the previous one).
  virtual bool frame(VideoFrame& out) = 0;
  // Called from a player thread when frame()/state() may have changed, so an
  // idle UI can sleep. Must only post a wakeup.
  virtual void setWake(std::function<void()> wake) = 0;

  virtual PlaybackStats stats() const = 0;
};

} // namespace shard::media
