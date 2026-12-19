#include "encode/surface_input.h"

#include "gpu/linux/egl_device.h"

#include <cstring>
#include <mutex>
#include <utility>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
}

namespace shard {

namespace {

// Surfaces shared by drawing, the queue and the encoder: what the encoder holds
// plus a few frames a busy one may fall behind before frames are skipped.
constexpr int kTextureSurfaces = 10;
constexpr int kReadbackSlots = 5;

std::string avError(const char* what, int code)
{
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof(text));
  return std::string(what) + " failed: " + text;
}

// Waits for the GPU without a context. False once cancelled.
bool waitFor(EGLDisplay display, EGLSync& sync, const std::atomic<bool>& cancelled)
{
  bool done = sync == EGL_NO_SYNC;
  while (!done && !cancelled.load()) {
    constexpr EGLTime kStepNs = 20'000'000;
    // Anything but a timeout ends the wait: after a GPU reset nothing signals.
    done = eglClientWaitSync(display, sync, 0, kStepNs) != EGL_TIMEOUT_EXPIRED;
  }
  if (sync != EGL_NO_SYNC)
    eglDestroySync(display, std::exchange(sync, EGL_NO_SYNC));
  return done;
}

// NV12 surfaces of the video encoder on the GPU the picture is drawn with.
class VaapiFrames {
public:
  VaapiFrames() = default;
  VaapiFrames(const VaapiFrames&) = delete;
  VaapiFrames& operator=(const VaapiFrames&) = delete;
  ~VaapiFrames()
  {
    av_buffer_unref(&frames_);
    av_buffer_unref(&device_);
  }

  bool init(const gpu::EglDevice& gpu, int width, int height, std::string& error)
  {
    if (gpu.renderNode().empty()) {
      error = "no GPU with a video encoder";
      return false;
    }
    int code = av_hwdevice_ctx_create(&device_, AV_HWDEVICE_TYPE_VAAPI, gpu.renderNode().c_str(), nullptr, 0);
    if (code < 0) {
      error = avError(("VA-API on " + gpu.renderNode()).c_str(), code);
      return false;
    }
    frames_ = av_hwframe_ctx_alloc(device_);
    if (!frames_) {
      error = "out of memory";
      return false;
    }
    auto* frames = reinterpret_cast<AVHWFramesContext*>(frames_->data);
    frames->format = AV_PIX_FMT_VAAPI;
    frames->sw_format = AV_PIX_FMT_NV12;
    frames->width = width;
    frames->height = height;
    code = av_hwframe_ctx_init(frames_);
    if (code < 0)
      error = avError("NV12 surface pool", code);
    return code >= 0;
  }

  AVBufferRef* context() const { return frames_; }

  AVFrame* allocate(std::string* error = nullptr) const
  {
    AVFrame* frame = av_frame_alloc();
    const int code = frame ? av_hwframe_get_buffer(frames_, frame, 0) : AVERROR(ENOMEM);
    if (code < 0) {
      av_frame_free(&frame);
      if (error)
        *error = avError("NV12 surface", code);
    }
    return frame;
  }

private:
  AVBufferRef* device_ = nullptr;
  AVBufferRef* frames_ = nullptr;
};

// The encoder's own surfaces, drawn into as textures.
class TextureInput final : public SurfaceInput {
public:
  explicit TextureInput(gpu::EglDevice& gpu) : gpu_(gpu) {}

  ~TextureInput() override
  {
    av_frame_free(&acquired_);
    gpu::EglDevice::Use use(gpu_);
    for (auto& surface : surfaces_) {
      if (surface.drawn != EGL_NO_SYNC)
        eglDestroySync(gpu_.display(), surface.drawn);
      if (use)
        for (GLuint texture : {surface.planes.luma, surface.planes.chroma})
          if (texture)
            gpu_.gl().DeleteTextures(1, &texture);
      av_frame_free(&surface.frame);
    }
  }

  bool init(int width, int height, std::string& error)
  {
    if (!frames_.init(gpu_, width, height, error))
      return false;
    gpu::EglDevice::Use use(gpu_);
    if (!use) {
      error = "no OpenGL context";
      return false;
    }
    for (auto& surface : surfaces_) {
      surface.frame = frames_.allocate(&error);
      if (!surface.frame || !importPlanes(surface, error))
        return false;
    }
    return true;
  }

  int pixelFormat() const override { return AV_PIX_FMT_VAAPI; }
  AVBufferRef* framesContext() const override { return frames_.context(); }

  bool acquire(RenderTarget& target) override
  {
    if (!acquired_) {
      // A surface is free once only our own reference is left. Oldest first, so
      // the GPU is least likely to still read it.
      for (int i = 0; i < kTextureSurfaces && !acquired_; ++i) {
        const int slot = (next_ + i) % kTextureSurfaces;
        if (av_buffer_is_writable(surfaces_[slot].frame->buf[0])) {
          acquired_ = av_frame_clone(surfaces_[slot].frame);
          slot_ = slot;
        }
      }
      if (!acquired_)
        return false;
      next_ = (slot_ + 1) % kTextureSurfaces;
    }
    target = {&surfaces_[slot_].planes, 0, static_cast<uint32_t>(acquired_->width),
              static_cast<uint32_t>(acquired_->height)};
    return true;
  }

  void drawn() override
  {
    // A surface drawn but never taken is drawn again.
    EGLSync& sync = surfaces_[slot_].drawn;
    if (sync != EGL_NO_SYNC)
      eglDestroySync(gpu_.display(), sync);
    sync = eglCreateSync(gpu_.display(), EGL_SYNC_FENCE, nullptr);
  }

  Ticket take() override { return {std::exchange(acquired_, nullptr), slot_}; }

  // The encoder reads the surface without knowing about OpenGL, so the drawing
  // has to be finished.
  AVFrame* frame(Ticket& ticket, const std::atomic<bool>& cancelled) override
  {
    if (!ticket.frame || !waitFor(gpu_.display(), surfaces_[ticket.slot].drawn, cancelled))
      av_frame_free(&ticket.frame);
    return std::exchange(ticket.frame, nullptr);
  }

  void discard(Ticket& ticket) override { av_frame_free(&ticket.frame); }

private:
  struct Surface {
    AVFrame* frame = nullptr;
    gpu::Nv12Target planes;
    EGLSync drawn = EGL_NO_SYNC; // handed over with the frame, so never shared by two threads
  };

  bool importPlanes(Surface& surface, std::string& error) const
  {
    AVFrame* mapped = av_frame_alloc();
    if (mapped)
      mapped->format = AV_PIX_FMT_DRM_PRIME;
    const int code = mapped ? av_hwframe_map(mapped, surface.frame, AV_HWFRAME_MAP_WRITE) : AVERROR(ENOMEM);
    bool ok = code >= 0;
    if (!ok)
      error = avError("sharing an encoder surface", code);
    else
      ok = importDescriptor(*reinterpret_cast<const AVDRMFrameDescriptor*>(mapped->data[0]), surface, error);
    av_frame_free(&mapped); // closes the file descriptors; the textures keep the memory
    return ok;
  }

  bool importDescriptor(const AVDRMFrameDescriptor& drm, Surface& surface, std::string& error) const
  {
    if (drm.nb_layers != 2) {
      error = "the encoder's surfaces do not have two planes";
      return false;
    }
    for (int i = 0; i < 2; ++i) {
      const AVDRMLayerDescriptor& layer = drm.layers[i];
      if (layer.nb_planes < 1 || layer.nb_planes > gpu::kMaxDmaBufPlanes) {
        error = "the encoder's surfaces have an unknown layout";
        return false;
      }
      gpu::DmaBufImage image;
      image.width = static_cast<uint32_t>(i ? surface.frame->width / 2 : surface.frame->width);
      image.height = static_cast<uint32_t>(i ? surface.frame->height / 2 : surface.frame->height);
      image.format = layer.format;
      image.modifier = drm.objects[layer.planes[0].object_index].format_modifier;
      image.planeCount = layer.nb_planes;
      for (int p = 0; p < layer.nb_planes; ++p) {
        const AVDRMPlaneDescriptor& plane = layer.planes[p];
        image.planes[p] = {drm.objects[plane.object_index].fd, static_cast<uint32_t>(plane.offset),
                           static_cast<uint32_t>(plane.pitch)};
      }
      GLuint& texture = i ? surface.planes.chroma : surface.planes.luma;
      texture = gpu_.importTexture(image, error);
      if (!texture)
        return false;
      if (!gpu_.canDrawInto(texture)) {
        error = "the GPU cannot draw into the encoder's surfaces";
        return false;
      }
    }
    return true;
  }

  gpu::EglDevice& gpu_;
  VaapiFrames frames_;
  Surface surfaces_[kTextureSurfaces];
  int next_ = 0;
  int slot_ = 0;
  AVFrame* acquired_ = nullptr;
};

// Frames in system memory, for CPU encoders and NVENC. With `upload` they go
// back into a VA-API surface, for drivers that cannot share theirs.
class ReadbackInput final : public SurfaceInput {
public:
  explicit ReadbackInput(gpu::EglDevice& gpu) : gpu_(gpu) {}

  ~ReadbackInput() override
  {
    av_frame_free(&cpu_);
    gpu::EglDevice::Use use(gpu_);
    for (auto& slot : slots_) {
      if (slot.copied != EGL_NO_SYNC)
        eglDestroySync(gpu_.display(), slot.copied);
      if (use && slot.buffer)
        gpu_.gl().DeleteBuffers(1, &slot.buffer);
    }
    if (use)
      for (GLuint texture : {planes_.luma, planes_.chroma})
        if (texture)
          gpu_.gl().DeleteTextures(1, &texture);
  }

  bool init(bool upload, int width, int height, std::string& error)
  {
    width_ = width;
    height_ = height;
    stride_ = (width + 3) & ~3; // GL_PACK_ALIGNMENT
    upload_ = upload;
    if (upload && !frames_.init(gpu_, width, height, error))
      return false;
    cpu_ = av_frame_alloc();
    gpu::EglDevice::Use use(gpu_);
    if (!cpu_ || !use) {
      error = cpu_ ? "no OpenGL context" : "out of memory";
      return false;
    }
    const auto& gl = gpu_.gl();
    planes_.luma = gl.texture(GL_R8, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    planes_.chroma = gl.texture(GL_RG8, static_cast<uint32_t>(width / 2), static_cast<uint32_t>(height / 2));
    if (!planes_.luma || !planes_.chroma) {
      error = "NV12 readback surfaces could not be created";
      return false;
    }
    const GLsizeiptr bytes = static_cast<GLsizeiptr>(stride_) * height * 3 / 2;
    constexpr GLbitfield kMapping = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    for (auto& slot : slots_) {
      gl.GenBuffers(1, &slot.buffer);
      gl.BindBuffer(GL_PIXEL_PACK_BUFFER, slot.buffer);
      gl.BufferStorage(GL_PIXEL_PACK_BUFFER, bytes, nullptr, kMapping | GL_CLIENT_STORAGE_BIT);
      slot.pixels = static_cast<const uint8_t*>(gl.MapBufferRange(GL_PIXEL_PACK_BUFFER, 0, bytes, kMapping));
      gl.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      if (!slot.pixels) {
        error = "readback buffer could not be mapped";
        return false;
      }
    }
    return true;
  }

  int pixelFormat() const override { return upload_ ? AV_PIX_FMT_VAAPI : AV_PIX_FMT_NV12; }
  AVBufferRef* framesContext() const override { return frames_.context(); }

  // One surface is enough: the copy is queued right after the drawing, so the
  // next frame may be drawn over it.
  bool acquire(RenderTarget& target) override
  {
    if (slot_ < 0) {
      std::lock_guard<std::mutex> lock(mutex_);
      for (int i = 0; i < kReadbackSlots && slot_ < 0; ++i) {
        if (!slots_[i].busy) {
          slots_[i].busy = true;
          slot_ = i;
        }
      }
    }
    if (slot_ < 0)
      return false;
    target = {&planes_, 0, static_cast<uint32_t>(width_), static_cast<uint32_t>(height_)};
    return true;
  }

  void drawn() override
  {
    const auto& gl = gpu_.gl();
    Slot& slot = slots_[slot_];
    gl.BindBuffer(GL_PIXEL_PACK_BUFFER, slot.buffer);
    if (gpu_.drawInto(planes_.luma, static_cast<uint32_t>(width_), static_cast<uint32_t>(height_)))
      gl.ReadPixels(0, 0, width_, height_, GL_RED, GL_UNSIGNED_BYTE, nullptr);
    if (gpu_.drawInto(planes_.chroma, static_cast<uint32_t>(width_ / 2), static_cast<uint32_t>(height_ / 2)))
      gl.ReadPixels(0, 0, width_ / 2, height_ / 2, GL_RG, GL_UNSIGNED_BYTE,
                    reinterpret_cast<void*>(static_cast<uintptr_t>(stride_) * static_cast<uintptr_t>(height_)));
    gl.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    if (slot.copied != EGL_NO_SYNC)
      eglDestroySync(gpu_.display(), slot.copied);
    slot.copied = eglCreateSync(gpu_.display(), EGL_SYNC_FENCE, nullptr);
  }

  Ticket take() override { return {nullptr, std::exchange(slot_, -1)}; }

  AVFrame* frame(Ticket& ticket, const std::atomic<bool>& cancelled) override
  {
    Slot& slot = slots_[ticket.slot];
    AVFrame* result = nullptr;
    if (waitFor(gpu_.display(), slot.copied, cancelled) && ensureCpuFrame()) {
      copyPlane(cpu_->data[0], cpu_->linesize[0], slot.pixels, height_);
      copyPlane(cpu_->data[1], cpu_->linesize[1], slot.pixels + static_cast<size_t>(stride_) * static_cast<size_t>(height_),
                height_ / 2);
      if (!upload_)
        result = av_frame_clone(cpu_);
      else if ((result = frames_.allocate()) && av_hwframe_transfer_data(result, cpu_, 0) < 0)
        av_frame_free(&result);
    }
    discard(ticket);
    return result;
  }

  void discard(Ticket& ticket) override
  {
    if (ticket.slot < 0)
      return;
    std::lock_guard<std::mutex> lock(mutex_);
    slots_[ticket.slot].busy = false;
    ticket.slot = -1;
  }

private:
  struct Slot {
    GLuint buffer = 0;
    const uint8_t* pixels = nullptr; // mapped for the buffer's whole life
    EGLSync copied = EGL_NO_SYNC;
    bool busy = false;
  };

  // CPU encoders copy their input, so one buffer is normally reused forever.
  bool ensureCpuFrame()
  {
    if (cpu_->buf[0] && av_frame_is_writable(cpu_))
      return true;
    av_frame_unref(cpu_);
    cpu_->format = AV_PIX_FMT_NV12;
    cpu_->width = width_;
    cpu_->height = height_;
    return av_frame_get_buffer(cpu_, 0) >= 0;
  }

  void copyPlane(uint8_t* to, int toStride, const uint8_t* from, int rows) const
  {
    for (int y = 0; y < rows; ++y)
      std::memcpy(to + static_cast<ptrdiff_t>(y) * toStride, from + static_cast<ptrdiff_t>(y) * stride_,
                  static_cast<size_t>(width_));
  }

  gpu::EglDevice& gpu_;
  VaapiFrames frames_;
  bool upload_ = false;
  int width_ = 0, height_ = 0, stride_ = 0;
  gpu::Nv12Target planes_;
  std::mutex mutex_; // Slot::busy
  Slot slots_[kReadbackSlots];
  int slot_ = -1; // acquired by the render thread
  AVFrame* cpu_ = nullptr;
};

} // namespace

std::unique_ptr<SurfaceInput> SurfaceInput::create(gpu::Device& device, Mode mode, int width, int height,
                                                   std::string& error)
{
  auto& gpu = gpu::egl(device);
  if (mode == Mode::QsvMapped) {
    error = "Quick Sync is reached through VA-API on Linux";
    return nullptr;
  }
  if (mode == Mode::Texture) {
    auto input = std::make_unique<TextureInput>(gpu);
    return input->init(width, height, error) ? std::move(input) : nullptr;
  }
  auto input = std::make_unique<ReadbackInput>(gpu);
  return input->init(mode == Mode::Upload, width, height, error) ? std::move(input) : nullptr;
}

} // namespace shard
