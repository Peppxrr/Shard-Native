// How composed frames reach an encoder. FFmpeg types, so only encode/ includes
// this.
#pragma once

#include "compositor/compositor.h"
#include "gpu/device.h"

#include <atomic>
#include <memory>
#include <string>

struct AVFrame;
struct AVBufferRef;

namespace shard {

class SurfaceInput {
public:
  enum class Mode {
    Texture,  // the encoder reads the NV12 texture itself
    QsvMapped, // the same texture, wrapped in a Quick Sync surface
    Readback, // copied to system memory for CPU encoders and other GPUs
    Upload,   // Linux: copied to system memory and from there into a VA-API surface
  };

  static std::unique_ptr<SurfaceInput> create(gpu::Device& device, Mode mode, int width, int height,
                                              std::string& error);
  virtual ~SurfaceInput() = default;

  // AVCodecContext::pix_fmt and hw_frames_ctx (null for Readback).
  virtual int pixelFormat() const = 0;
  virtual AVBufferRef* framesContext() const = 0;

  // ---- render thread
  // False while the encoder holds every surface. A surface that was acquired
  // but never taken is handed out again.
  virtual bool acquire(RenderTarget& target) = 0;
  // Queue GPU work that must follow the drawing, before the frame is flushed.
  virtual void drawn() = 0;
  // Take the drawn surface; the ticket goes to frame() in the same order.
  struct Ticket {
    AVFrame* frame = nullptr; // owned by the ticket until frame() consumes it
    int slot = -1;
  };
  virtual Ticket take() = 0;

  // ---- encoder thread
  // Encoder-ready frame for a ticket, or null once `cancelled` is set while the
  // GPU is still busy. Owned by the caller. Must not hold the graphics context
  // while waiting.
  virtual AVFrame* frame(Ticket& ticket, const std::atomic<bool>& cancelled) = 0;
  virtual void discard(Ticket& ticket) = 0;
};

} // namespace shard
