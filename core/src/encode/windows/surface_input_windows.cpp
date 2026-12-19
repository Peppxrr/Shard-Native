#include "encode/surface_input.h"

#include "gpu/windows/d3d11_device.h"

#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}

using Microsoft::WRL::ComPtr;

namespace shard {

namespace {

// Surfaces shared by drawing, the queue and the encoder. NVENC keeps up to four
// while it reorders B-frames; the rest lets a busy encoder fall a few frames
// behind before frames are skipped.
constexpr int kTextureSurfaces = 10;
constexpr int kReadbackSlots = 5;

std::string avError(const char* what, int code)
{
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof(text));
  return std::string(what) + " failed: " + text;
}

std::string hresultError(const char* what, HRESULT hr)
{
  char text[128];
  snprintf(text, sizeof(text), "%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
  return text;
}

// FFmpeg shares our immediate context, so it has to take the same lock.
void lockContext(void* context) { static_cast<ID3D11Multithread*>(context)->Enter(); }
void unlockContext(void* context) { static_cast<ID3D11Multithread*>(context)->Leave(); }

class TextureInput final : public SurfaceInput {
public:
  ~TextureInput() override
  {
    av_frame_free(&acquired_);
    for (auto& surface : surfaces_)
      av_frame_free(&surface);
    av_buffer_unref(&qsvFrames_);
    av_buffer_unref(&qsvDevice_);
    av_buffer_unref(&frames_);
    av_buffer_unref(&device_);
  }

  bool init(gpu::D3D11Device& gpu, bool qsv, int width, int height, std::string& error)
  {
    device_ = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!device_) {
      error = "out of memory";
      return false;
    }
    auto* hw = static_cast<AVD3D11VADeviceContext*>(
        reinterpret_cast<AVHWDeviceContext*>(device_->data)->hwctx);
    hw->device = gpu.device();
    hw->device->AddRef(); // released with the AVHWDeviceContext
    hw->device_context = gpu.context();
    hw->device_context->AddRef();
    if (SUCCEEDED(gpu.context()->QueryInterface(IID_PPV_ARGS(&multithread_)))) {
      hw->lock = lockContext;
      hw->unlock = unlockContext;
      hw->lock_ctx = multithread_.Get();
    }
    int code = av_hwdevice_ctx_init(device_);
    if (code < 0) {
      error = avError("D3D11 video device", code);
      return false;
    }
    frames_ = av_hwframe_ctx_alloc(device_);
    if (!frames_) {
      error = "out of memory";
      return false;
    }
    auto* frames = reinterpret_cast<AVHWFramesContext*>(frames_->data);
    frames->format = AV_PIX_FMT_D3D11;
    frames->sw_format = AV_PIX_FMT_NV12;
    frames->width = width;
    frames->height = height;
    // Quick Sync only takes slices of one array texture. NVIDIA's driver cannot
    // render to an NV12 array this large, so everyone else gets a texture per
    // surface (pool size 0).
    frames->initial_pool_size = qsv ? kTextureSurfaces : 0;
    static_cast<AVD3D11VAFramesContext*>(frames->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET;
    code = av_hwframe_ctx_init(frames_);
    if (code < 0) {
      error = avError("NV12 surface pool", code);
      return false;
    }
    for (auto& surface : surfaces_) {
      surface = av_frame_alloc();
      code = surface ? av_hwframe_get_buffer(frames_, surface, 0) : AVERROR(ENOMEM);
      if (code < 0) {
        error = avError("NV12 surface", code);
        return false;
      }
    }
    if (!qsv)
      return true;
    code = av_hwdevice_ctx_create_derived(&qsvDevice_, AV_HWDEVICE_TYPE_QSV, device_, 0);
    if (code < 0) {
      error = avError("Quick Sync device", code);
      return false;
    }
    code = av_hwframe_ctx_create_derived(&qsvFrames_, AV_PIX_FMT_QSV, qsvDevice_, frames_, AV_HWFRAME_MAP_DIRECT);
    if (code < 0) {
      error = avError("Quick Sync surfaces", code);
      return false;
    }
    return true;
  }

  int pixelFormat() const override { return qsvFrames_ ? AV_PIX_FMT_QSV : AV_PIX_FMT_D3D11; }
  AVBufferRef* framesContext() const override { return qsvFrames_ ? qsvFrames_ : frames_; }

  bool acquire(RenderTarget& target) override
  {
    if (!acquired_) {
      // A surface is free once only our own reference is left. Oldest first, so
      // the GPU is least likely to still read it.
      for (int i = 0; i < kTextureSurfaces && !acquired_; ++i) {
        AVFrame* surface = surfaces_[(next_ + i) % kTextureSurfaces];
        if (av_buffer_is_writable(surface->buf[0])) {
          acquired_ = av_frame_clone(surface);
          next_ = (next_ + i + 1) % kTextureSurfaces;
        }
      }
      if (!acquired_)
        return false;
    }
    target.texture = acquired_->data[0];
    target.slice = static_cast<uint32_t>(reinterpret_cast<intptr_t>(acquired_->data[1]));
    target.width = static_cast<uint32_t>(acquired_->width);
    target.height = static_cast<uint32_t>(acquired_->height);
    return true;
  }

  void drawn() override {}

  Ticket take() override
  {
    Ticket ticket;
    std::swap(ticket.frame, acquired_);
    return ticket;
  }

  AVFrame* frame(Ticket& ticket, const std::atomic<bool>&) override
  {
    AVFrame* source = ticket.frame;
    ticket.frame = nullptr;
    if (!source || !qsvFrames_)
      return source;
    AVFrame* mapped = av_frame_alloc();
    if (mapped) {
      mapped->format = AV_PIX_FMT_QSV;
      mapped->hw_frames_ctx = av_buffer_ref(qsvFrames_);
      if (av_hwframe_map(mapped, source, AV_HWFRAME_MAP_DIRECT | AV_HWFRAME_MAP_READ) < 0)
        av_frame_free(&mapped);
    }
    av_frame_free(&source); // the mapping keeps its own reference
    return mapped;
  }

  void discard(Ticket& ticket) override { av_frame_free(&ticket.frame); }

private:
  ComPtr<ID3D11Multithread> multithread_;
  AVBufferRef* device_ = nullptr;
  AVBufferRef* frames_ = nullptr;
  AVBufferRef* qsvDevice_ = nullptr;
  AVBufferRef* qsvFrames_ = nullptr;
  AVFrame* surfaces_[kTextureSurfaces] = {};
  int next_ = 0;
  AVFrame* acquired_ = nullptr;
};

class ReadbackInput final : public SurfaceInput {
public:
  ~ReadbackInput() override
  {
    av_frame_free(&cpu_);
    if (ready_)
      CloseHandle(ready_);
  }

  bool init(gpu::D3D11Device& gpu, int width, int height, std::string& error)
  {
    device_ = gpu.device();
    context_ = gpu.context();
    width_ = width;
    height_ = height;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    HRESULT hr = device_->CreateTexture2D(&desc, nullptr, &surface_);
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (auto& slot : slots_)
      if (SUCCEEDED(hr))
        hr = device_->CreateTexture2D(&desc, nullptr, &slot.staging);
    if (SUCCEEDED(hr))
      hr = device_->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    cpu_ = av_frame_alloc();
    if (FAILED(hr) || !ready_ || !cpu_) {
      error = hresultError("NV12 readback surfaces", hr);
      return false;
    }
    return true;
  }

  int pixelFormat() const override { return AV_PIX_FMT_NV12; }
  AVBufferRef* framesContext() const override { return nullptr; }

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
    target = {surface_.Get(), 0, static_cast<uint32_t>(width_), static_cast<uint32_t>(height_)};
    return true;
  }

  void drawn() override
  {
    context_->CopyResource(slots_[slot_].staging.Get(), surface_.Get());
    slots_[slot_].fence = ++fenceValue_;
    context_->Signal(fence_.Get(), fenceValue_);
  }

  Ticket take() override
  {
    Ticket ticket;
    std::swap(ticket.slot, slot_);
    return ticket;
  }

  AVFrame* frame(Ticket& ticket, const std::atomic<bool>& cancelled) override
  {
    Slot& slot = slots_[ticket.slot];
    AVFrame* result = nullptr;
    // Wait on the fence instead of in Map(): a blocking Map would hold the
    // context lock and stall the render thread.
    while (fence_->GetCompletedValue() < slot.fence && !cancelled.load()) {
      if (FAILED(fence_->SetEventOnCompletion(slot.fence, ready_)))
        break;
      WaitForSingleObject(ready_, 20);
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    // NVIDIA's driver answers the first Map after a fence with "still drawing"
    // and only then notices that the copy is done.
    HRESULT hr = DXGI_ERROR_WAS_STILL_DRAWING;
    for (int attempt = 0; !cancelled.load(); ++attempt) {
      hr = context_->Map(slot.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
      if (hr != DXGI_ERROR_WAS_STILL_DRAWING)
        break;
      if (attempt > 2)
        Sleep(1);
    }
    if (SUCCEEDED(hr)) {
      if (ensureCpuFrame()) {
        const auto* source = static_cast<const uint8_t*>(mapped.pData);
        copyPlane(cpu_->data[0], cpu_->linesize[0], source, mapped.RowPitch, height_);
        copyPlane(cpu_->data[1], cpu_->linesize[1], source + static_cast<size_t>(mapped.RowPitch) * height_,
                  mapped.RowPitch, height_ / 2);
        result = av_frame_clone(cpu_);
      }
      context_->Unmap(slot.staging.Get(), 0);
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
    ComPtr<ID3D11Texture2D> staging;
    uint64_t fence = 0;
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

  void copyPlane(uint8_t* to, int toStride, const uint8_t* from, uint32_t fromStride, int rows) const
  {
    for (int y = 0; y < rows; ++y)
      std::memcpy(to + static_cast<ptrdiff_t>(y) * toStride, from + static_cast<size_t>(y) * fromStride,
                  static_cast<size_t>(width_));
  }

  ID3D11Device5* device_ = nullptr;
  ID3D11DeviceContext4* context_ = nullptr;
  int width_ = 0, height_ = 0;
  ComPtr<ID3D11Texture2D> surface_;
  ComPtr<ID3D11Fence> fence_;
  uint64_t fenceValue_ = 0;
  HANDLE ready_ = nullptr;
  std::mutex mutex_; // Slot::busy
  Slot slots_[kReadbackSlots];
  int slot_ = -1; // acquired by the render thread
  AVFrame* cpu_ = nullptr;
};

} // namespace

std::unique_ptr<SurfaceInput> SurfaceInput::create(gpu::Device& device, Mode mode, int width, int height,
                                                   std::string& error)
{
  auto& d3d = gpu::d3d11(device);
  if (mode == Mode::Readback || mode == Mode::Upload) {
    auto input = std::make_unique<ReadbackInput>();
    return input->init(d3d, width, height, error) ? std::move(input) : nullptr;
  }
  auto input = std::make_unique<TextureInput>();
  return input->init(d3d, mode == Mode::QsvMapped, width, height, error) ? std::move(input) : nullptr;
}

} // namespace shard
