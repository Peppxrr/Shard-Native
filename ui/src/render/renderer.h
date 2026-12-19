// What the UI runtime needs from a graphics backend. One renderer draws one
// window (or one offscreen image); all windows share one device and what was
// uploaded to it. Every call happens on the UI thread.
#pragma once

#include "shard/media/player.h"

#include <RmlUi/Core/RenderInterface.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct SDL_Window;

namespace shard::ui {

struct RendererOptions {
  SDL_Window* window = nullptr; // null renders offscreen
  int width = 0, height = 0;    // pixels
  bool software = false;        // CPU rasteriser, the same output on every machine (tests)
  bool opengl = false;          // on Windows as well; there is nothing else on Linux
  Rml::Colourb background = {16, 16, 18, 255};
};

// 8-bit RGBA, top row first.
struct PixelImage {
  int width = 0, height = 0;
  std::vector<uint8_t> rgba;
};

enum class FrameResult : uint8_t {
  Presented, // new pixels are on their way to the screen
  Unchanged, // identical to the last frame; nothing was submitted to the GPU
  Skipped,   // nothing to draw to (hidden, minimised, device being recreated)
};

struct RenderStats {
  std::string adapter;
  std::string api;
  uint64_t framesPresented = 0, framesUnchanged = 0;
  uint32_t commands = 0;       // recorded in the last frame
  double replayMs = 0;         // CPU time to submit the last presented frame
  uint64_t layerBytes = 0;     // render targets, masks and filter scratch
  uint64_t textureBytes = 0;   // glyph atlases, images, cached shadows
  uint64_t geometryBytes = 0;  // vertex and index buffers
  uint64_t dedicatedBytes = 0; // video memory of this process as reported by the OS (0 = unknown)
};

class Renderer {
public:
  // Whether create() will use OpenGL, which the window has to be made for.
  // Chooses the pixels that window gets.
  static bool preparesOpenGl(const RendererOptions& options);
  static std::unique_ptr<Renderer> create(const RendererOptions& options, std::string& error);
  virtual ~Renderer() = default;
  // For another window. It has the same rml(), because RmlUi shares cached
  // shadows and textures between its contexts. Must not outlive this one.
  virtual std::unique_ptr<Renderer> createSibling(const RendererOptions& options, std::string& error) = 0;

  // Install with Rml::SetRenderInterface before Rml::Initialise and keep the
  // renderer alive until after Rml::Shutdown.
  virtual Rml::RenderInterface& rml() = 0;

  virtual void resize(int width, int height) = 0;
  // Colour behind the page: the first thing on screen and what a window edge
  // shows while it is being dragged out.
  virtual void setBackground(Rml::Colourb color) = 0;

  // Blocks until the display can take another frame, so input sampled after it
  // is as fresh as possible. Returns false when there is nothing to draw to.
  virtual bool waitForFrame() = 0;
  virtual void beginFrame() = 0;
  // `force` presents even if the frame equals the previous one.
  virtual FrameResult endFrame(bool force) = 0;

  // Last rendered frame. Only offscreen renderers keep it.
  virtual bool readPixels(PixelImage& out) = 0;

  // Device for decoders. Objects created on it must be gone before
  // releaseDevice(); see onDeviceLost.
  virtual media::GpuContext gpuContext() = 0;

  // Drop render targets the last frames did not need.
  virtual void trim() = 0;
  // Free what this window has on the GPU, and the device with everything on it
  // unless another window still uses it. The next beginFrame() starts over;
  // RmlUi recreates its geometry and textures on demand.
  virtual void releaseDevice() = 0;
  virtual bool hasDevice() const = 0;
  // Called right before the device goes away, whether it was lost, the window
  // moved to another GPU or releaseDevice() was called. Owners of decoders and
  // GPU images drop them here.
  virtual void onDeviceLost(std::function<void()> callback) = 0;
  // The window may have moved to a monitor on another GPU.
  virtual void displayChanged() = 0;

  virtual RenderStats stats() const = 0;
};

} // namespace shard::ui
