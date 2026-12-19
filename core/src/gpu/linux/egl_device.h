// The GPU device on Linux: a desktop OpenGL context without any window, on an
// EGL device (EGL_EXT_platform_device).
//
// OpenGL contexts belong to threads. The render thread gets its own on first
// use and keeps it until it ends; every other thread borrows one shared
// context for a moment. Textures, buffers and programs are common to all.
#pragma once

#include "gpu/device.h"
#include "gpu/linux/dma_buf.h"
#include "gpu/linux/gl_functions.h"
#include "gpu/texture.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace shard::gpu {

// NV12 planes an encoder reads, as RenderTarget::texture points to them.
struct Nv12Target {
  GLuint luma = 0;   // R8, full size
  GLuint chroma = 0; // RG8, half size
};

inline TextureView textureView(GLuint name)
{
  return {reinterpret_cast<void*>(static_cast<uintptr_t>(name))};
}
inline GLuint textureName(TextureView view)
{
  return static_cast<GLuint>(reinterpret_cast<uintptr_t>(view.handle));
}

class EglDevice final : public Device {
public:
  explicit EglDevice(const GraphicsAdapterInfo& adapter) : adapter_(adapter) {}
  ~EglDevice() override;
  EglDevice(const EglDevice&) = delete;
  EglDevice& operator=(const EglDevice&) = delete;

  bool open(std::string& error);

  const GraphicsAdapterInfo& adapter() const override { return adapter_; }
  PriorityResult gpuPriority() const override { return priority_; }
  bool lost() const override { return lost_.load(std::memory_order_relaxed); }

  const GlFunctions& gl() const { return gl_; }
  EGLDisplay display() const { return display_; }
  // "/dev/dri/renderD128"; empty for a software renderer.
  const std::string& renderNode() const { return renderNode_; }
  // Identity Vulkan knows the GPU by; zeros when the driver does not tell.
  const std::array<uint8_t, 16>& uuid() const { return uuid_; }

  // A format pictures can be imported in as 2D textures, with the layouts.
  struct ImportFormat {
    uint32_t drm = 0;
    std::vector<uint64_t> modifiers;
  };
  const std::vector<ImportFormat>& importFormats() const { return importFormats_; }

  // Render thread, at the start of everything it does with the GPU. Cheap once
  // done. False when no context could be made.
  bool attachThread();

  // Any thread, for creating and deleting objects. Work is flushed at the end,
  // so other threads see it.
  class Use {
  public:
    explicit Use(EglDevice& device);
    ~Use();
    Use(const Use&) = delete;
    Use& operator=(const Use&) = delete;
    explicit operator bool() const { return current_; }

  private:
    EglDevice& device_;
    std::unique_lock<std::mutex> lock_; // not held on an attached thread
    bool current_ = false;
  };

  // Needs a current context. The texture keeps the memory; the file
  // descriptors stay the caller's.
  GLuint importTexture(const DmaBufImage& image, std::string& error) const;

  // Render thread: draw into the whole of `texture` next. False when the
  // driver cannot.
  bool drawInto(GLuint texture, uint32_t width, uint32_t height);
  // Whether drawInto() will work; needs a current context.
  bool canDrawInto(GLuint texture) const;

  // Render thread, once a frame: notices a GPU reset.
  void checkReset();

private:
  struct ThreadContext;
  static thread_local ThreadContext thread_;

  bool openDisplay(EGLDeviceEXT device, std::string& error);
  EGLContext createContext(EGLContext shared) const;
  void readImportFormats();

  GraphicsAdapterInfo adapter_;
  PriorityResult priority_ = PriorityResult::Unknown;
  std::atomic<bool> lost_{false};
  EGLDisplay display_ = EGL_NO_DISPLAY;
  std::string extensions_;
  std::string renderNode_;
  std::array<uint8_t, 16> uuid_{};
  std::vector<ImportFormat> importFormats_;
  std::vector<EGLint> contextAttributes_;
  GlFunctions gl_;
  EGLContext loader_ = EGL_NO_CONTEXT;
  std::mutex loaderMutex_;
};

// The concrete device behind the interface.
EglDevice& egl(Device& device);

} // namespace shard::gpu
