#include "../gpu_frames.h"

#include "pixels.h"

#include <d3d11.h>
#include <d3d11_1.h>
#include <wrl/client.h>

extern "C" {
#include <libavutil/hwcontext_d3d11va.h>
}

namespace shard::exporter {

using Microsoft::WRL::ComPtr;

namespace {

// Quick Sync only maps pools of a fixed size. Covers what it queues at most.
constexpr int kQsvPoolSize = 32;

std::string failure(const char* what, HRESULT result)
{
  char text[96];
  snprintf(text, sizeof text, "%s (0x%08lX)", what, static_cast<unsigned long>(result));
  return text;
}

class ContextLock {
public:
  explicit ContextLock(AVD3D11VADeviceContext* device) : device_(device) { device_->lock(device_->lock_ctx); }
  ~ContextLock() { device_->unlock(device_->lock_ctx); }
  ContextLock(const ContextLock&) = delete;
  ContextLock& operator=(const ContextLock&) = delete;

private:
  AVD3D11VADeviceContext* device_;
};

class D3d11Frames final : public GpuFrames {
public:
  bool init(const ff::BufferRef& device, const std::string& encoder, Size size, std::string& error)
  {
    device_ = device;
    size_ = size;
    qsv_ = encoder.ends_with("_qsv");
    d3d_ = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(device_.get()->data)->hwctx);
    ff::BufferRef pool(av_hwframe_ctx_alloc(device_.get()));
    if (!pool) {
      error = "Out of memory";
      return false;
    }
    auto* frames = reinterpret_cast<AVHWFramesContext*>(pool.get()->data);
    frames->format = AV_PIX_FMT_D3D11;
    frames->sw_format = AV_PIX_FMT_NV12;
    frames->width = size.width;
    frames->height = size.height;
    frames->initial_pool_size = qsv_ ? kQsvPoolSize : 0;
    static_cast<AVD3D11VAFramesContext*>(frames->hwctx)->BindFlags =
        D3D11_BIND_RENDER_TARGET | (qsv_ ? 0u : static_cast<UINT>(D3D11_BIND_VIDEO_ENCODER));
    if (const int result = av_hwframe_ctx_init(pool.get()); result < 0) {
      error = "Could not create GPU pictures: " + ff::errorText(result);
      return false;
    }
    textures_ = pool;
    pool_ = pool;
    return !qsv_ || mapForQuickSync(error);
  }

  AVPixelFormat format() const override { return qsv_ ? AV_PIX_FMT_QSV : AV_PIX_FMT_D3D11; }
  const ff::BufferRef& pool() const override { return pool_; }
  bool takesDecoderFrames() const override { return !qsv_; }

  ff::FramePtr scale(const AVFrame& source, std::string& error) override
  {
    ff::FramePtr target = ff::makeFrame();
    if (const int result = av_hwframe_get_buffer(textures_.get(), target.get(), 0); result < 0) {
      error = "Out of GPU pictures: " + ff::errorText(result);
      return nullptr;
    }
    if (!blit(source, *target, error))
      return nullptr;
    av_frame_copy_props(target.get(), &source);
    return share(std::move(target), error);
  }

  ff::FramePtr black(std::string& error) override
  {
    ff::FramePtr picture = ff::makeFrame();
    picture->format = AV_PIX_FMT_NV12;
    picture->width = size_.width;
    picture->height = size_.height;
    ff::FramePtr target = ff::makeFrame();
    int result = av_frame_get_buffer(picture.get(), 0);
    if (result >= 0) {
      const ptrdiff_t strides[4] = {picture->linesize[0], picture->linesize[1], 0, 0};
      av_image_fill_black(picture->data, strides, AV_PIX_FMT_NV12, AVCOL_RANGE_MPEG, size_.width, size_.height);
      result = av_hwframe_get_buffer(textures_.get(), target.get(), 0);
    }
    if (result >= 0)
      result = av_hwframe_transfer_data(target.get(), picture.get(), 0);
    if (result < 0) {
      error = "Could not create a black picture: " + ff::errorText(result);
      return nullptr;
    }
    return share(std::move(target), error);
  }

private:
  bool mapForQuickSync(std::string& error)
  {
    AVBufferRef* device = nullptr;
    int result = av_hwdevice_ctx_create_derived(&device, AV_HWDEVICE_TYPE_QSV, device_.get(), 0);
    quickSync_ = ff::BufferRef(device);
    AVBufferRef* frames = nullptr;
    if (result >= 0)
      result = av_hwframe_ctx_create_derived(&frames, AV_PIX_FMT_QSV, quickSync_.get(), textures_.get(),
                                             AV_HWFRAME_MAP_DIRECT);
    if (result < 0) {
      error = "Could not share pictures with Quick Sync: " + ff::errorText(result);
      return false;
    }
    pool_ = ff::BufferRef(frames);
    return true;
  }

  ff::FramePtr share(ff::FramePtr frame, std::string& error)
  {
    if (!qsv_)
      return frame;
    ff::FramePtr mapped = ff::makeFrame();
    mapped->format = AV_PIX_FMT_QSV;
    mapped->hw_frames_ctx = pool_.newRef();
    if (const int result = av_hwframe_map(mapped.get(), frame.get(), AV_HWFRAME_MAP_DIRECT); result < 0) {
      error = "Could not share a picture with Quick Sync: " + ff::errorText(result);
      return nullptr;
    }
    mapped->width = size_.width;
    mapped->height = size_.height;
    av_frame_copy_props(mapped.get(), frame.get());
    return mapped;
  }

  bool openProcessor(const AVFrame& source, std::string& error)
  {
    if (processor_ && sourceSize_ == Size{source.width, source.height})
      return true;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate = content.OutputFrameRate = {60, 1};
    content.InputWidth = static_cast<UINT>(source.width);
    content.InputHeight = static_cast<UINT>(source.height);
    content.OutputWidth = static_cast<UINT>(size_.width);
    content.OutputHeight = static_cast<UINT>(size_.height);
    content.Usage = D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;
    HRESULT result = d3d_->video_device->CreateVideoProcessorEnumerator(&content, enumerator_.ReleaseAndGetAddressOf());
    if (SUCCEEDED(result))
      result = d3d_->video_device->CreateVideoProcessor(enumerator_.Get(), 0, processor_.ReleaseAndGetAddressOf());
    if (FAILED(result)) {
      processor_.Reset();
      error = failure("No GPU scaler", result);
      return false;
    }
    sourceSize_ = {source.width, source.height};
    ID3D11VideoContext* context = d3d_->video_context;
    // No driver "enhancements", and the decoder's padding below the picture
    // stays out of it.
    context->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
    const RECT from{0, 0, source.width, source.height};
    const RECT to{0, 0, size_.width, size_.height};
    context->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &from);
    context->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &to);
    context->VideoProcessorSetOutputTargetRect(processor_.Get(), TRUE, &to);
    // The same on both sides, so colours pass through unchanged.
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE colors{};
    const AVColorSpace space = media::effectiveColorSpace(source);
    colors.YCbCr_Matrix = space == AVCOL_SPC_BT470BG || space == AVCOL_SPC_SMPTE170M ? 0 : 1;
    colors.Nominal_Range = source.color_range == AVCOL_RANGE_JPEG ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                                                                  : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    context->VideoProcessorSetStreamColorSpace(processor_.Get(), 0, &colors);
    context->VideoProcessorSetOutputColorSpace(processor_.Get(), &colors);
    return true;
  }

  bool blit(const AVFrame& source, const AVFrame& target, std::string& error)
  {
    const ContextLock lock(d3d_);
    if (!openProcessor(source, error))
      return false;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputDesc{};
    inputDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    inputDesc.Texture2D.ArraySlice = static_cast<UINT>(reinterpret_cast<intptr_t>(source.data[1]));
    ComPtr<ID3D11VideoProcessorInputView> input;
    HRESULT result = d3d_->video_device->CreateVideoProcessorInputView(
        reinterpret_cast<ID3D11Texture2D*>(source.data[0]), enumerator_.Get(), &inputDesc, &input);
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outputDesc{};
    outputDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11VideoProcessorOutputView> output;
    if (SUCCEEDED(result))
      result = d3d_->video_device->CreateVideoProcessorOutputView(reinterpret_cast<ID3D11Texture2D*>(target.data[0]),
                                                                  enumerator_.Get(), &outputDesc, &output);
    if (SUCCEEDED(result)) {
      D3D11_VIDEO_PROCESSOR_STREAM stream{};
      stream.Enable = TRUE;
      stream.pInputSurface = input.Get();
      result = d3d_->video_context->VideoProcessorBlt(processor_.Get(), output.Get(), 0, 1, &stream);
    }
    if (FAILED(result))
      error = failure("GPU scaling failed", result);
    return SUCCEEDED(result);
  }

  ff::BufferRef device_;
  ff::BufferRef quickSync_;
  ff::BufferRef textures_; // D3D11
  ff::BufferRef pool_;     // the same, as the encoder sees it
  AVD3D11VADeviceContext* d3d_ = nullptr;
  Size size_;
  Size sourceSize_;
  bool qsv_ = false;
  ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
  ComPtr<ID3D11VideoProcessor> processor_;
};

} // namespace

std::unique_ptr<GpuFrames> GpuFrames::create(const ff::BufferRef& device, const std::string& encoder, Size size,
                                             std::string& error)
{
  if (!device) {
    error = "no GPU decoder";
    return nullptr;
  }
  auto frames = std::make_unique<D3d11Frames>();
  return frames->init(device, encoder, size, error) ? std::move(frames) : nullptr;
}

} // namespace shard::exporter
