// One live capture backend (hook, WGC window, WGC monitor, portal, vkcapture).
//
// Threading:
//   - control thread: construction, destruction and every method in "control"
//     (SourceManager calls these with its own mutex held). They may block for
//     injection or WinRT calls but must never wait for the render thread.
//   - render thread: renderTick()/acquire()/releaseGpu(), called by the
//     VideoPipeline once per output frame with the GPU device current. They
//     must not block: no waits, no process/window enumeration, no logging
//     beyond logFormat() on a state change.
// Implementations synchronise the two sides themselves; a render-thread call
// that cannot take the source's lock immediately returns the previous state.
#pragma once

#include "capture_geometry.h"
#include "gpu/texture.h"

#include <cstdint>

namespace shard {

// Mouse pointer drawn over the source by the compositor, for backends whose
// texture does not already contain it. Position and size are source pixels.
struct CursorOverlay {
  gpu::TextureView texture; // straight-alpha BGRA/RGBA
  int32_t x = 0, y = 0;     // top-left, may be negative
  uint32_t width = 0, height = 0;
  // A monochrome cursor (text beam, cross), which can invert the pixels below
  // it. Its exact blend is color = src * (1 - dst) + dst * (1 - src.a), that is
  // D3D11_BLEND_INV_DEST_COLOR / D3D11_BLEND_INV_SRC_ALPHA. Drawn as straight
  // alpha instead, inverting pixels become white and white ones vanish.
  bool invert = false;
};

struct SourceFrame {
  gpu::TextureView texture;
  uint32_t width = 0, height = 0;
  gpu::ColorSpace colorSpace = gpu::ColorSpace::Srgb;
  bool flipY = false;
  // Changes whenever the texture may hold new content (best effort).
  uint64_t serial = 0;
  // When the content was presented/captured, on the media clock (clock.h).
  int64_t captureUs = 0;
  CursorOverlay cursor; // cursor.texture null when there is none to draw
};

class VideoSource {
public:
  virtual ~VideoSource() = default;

  // ---- any thread
  // Size of the last frame; invalid (0x0) while nothing is being captured.
  // Nonzero means "has a surface", not "is healthy" (docs/CAPTURE.md).
  virtual CaptureSize size() const = 0;

  // ---- control
  // A hidden source may release expensive capture sessions (WGC monitor) and
  // restart them when shown. The hook ignores this: hiding must not detach it.
  virtual void setVisible(bool) {}

  // ---- render thread
  // Advance internal state (poll shared handles, drain the frame pool).
  virtual void renderTick(int64_t nowUs) = 0;
  // Latest frame, valid until the next renderTick()/releaseGpu(). False when
  // there is none; `frame` is then unspecified.
  virtual bool acquire(SourceFrame& frame) = 0;
  // Drop every GPU object (device lost, or just before destruction).
  virtual void releaseGpu() = 0;
};

} // namespace shard
