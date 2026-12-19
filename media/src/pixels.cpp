#include "pixels.h"

#include <algorithm>
#include <cstring>

namespace shard::media {

std::filesystem::path pathFromUtf8(const std::string& path)
{
  return std::filesystem::path(std::u8string(path.begin(), path.end()));
}

AVColorSpace effectiveColorSpace(const AVFrame& frame)
{
  if (frame.colorspace != AVCOL_SPC_UNSPECIFIED && frame.colorspace != AVCOL_SPC_RESERVED)
    return frame.colorspace;
  return frame.height >= 720 || frame.width >= 1280 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
}

ff::FramePtr toSystemMemory(const AVFrame& frame, std::string& error)
{
  ff::FramePtr result = ff::makeFrame();
  int status = AVERROR(ENOMEM);
  if (result) {
    if (frame.hw_frames_ctx) {
      status = av_hwframe_transfer_data(result.get(), &frame, 0);
      if (status >= 0)
        status = av_frame_copy_props(result.get(), &frame);
      // Decoder surfaces are larger than the picture (1088 lines for 1080p).
      result->width = frame.width;
      result->height = frame.height;
    } else {
      status = av_frame_ref(result.get(), &frame);
    }
  }
  if (status < 0) {
    error = "Could not read the decoded picture: " + ff::errorText(status);
    return nullptr;
  }
  return result;
}

ff::FramePtr convertFrame(ff::SwsPtr& context, const AVFrame& source, AVPixelFormat format, int width, int height,
                          std::string& error, unsigned flags, int threads)
{
  if (!context) {
    context.reset(sws_alloc_context());
    if (!context) {
      error = "Out of memory";
      return nullptr;
    }
    context->flags = flags;
    context->threads = threads;
  }
  ff::FramePtr input = ff::makeFrame();
  ff::FramePtr output = ff::makeFrame();
  if (!input || !output || av_frame_ref(input.get(), &source) < 0) {
    error = "Out of memory";
    return nullptr;
  }
  input->colorspace = effectiveColorSpace(source);
  if (input->color_range == AVCOL_RANGE_UNSPECIFIED)
    input->color_range = AVCOL_RANGE_MPEG;
  output->format = format;
  output->width = width;
  output->height = height;
  output->color_primaries = input->color_primaries;
  output->color_trc = input->color_trc;
  output->chroma_location = input->chroma_location;
  if (av_pix_fmt_desc_get(format)->flags & AV_PIX_FMT_FLAG_RGB) {
    output->colorspace = AVCOL_SPC_RGB;
    output->color_range = AVCOL_RANGE_JPEG;
  } else {
    output->colorspace = input->colorspace;
    output->color_range = input->color_range;
  }
  int status = av_frame_get_buffer(output.get(), 0);
  if (status >= 0)
    status = sws_scale_frame(context.get(), output.get(), input.get());
  if (status < 0) {
    error = "Could not convert a picture: " + ff::errorText(status);
    return nullptr;
  }
  output->pts = source.pts;
  output->time_base = source.time_base;
  output->sample_aspect_ratio = source.sample_aspect_ratio;
  return output;
}

bool frameToImage(ff::SwsPtr& context, const AVFrame& frame, int maxWidth, int maxHeight, Image& out,
                  std::string& error)
{
  ff::FramePtr source = toSystemMemory(frame, error);
  if (!source)
    return false;
  if (source->width <= 0 || source->height <= 0) {
    error = "The picture is empty";
    return false;
  }
  const double scale = std::min({1.0, maxWidth > 0 ? static_cast<double>(maxWidth) / source->width : 1.0,
                                 maxHeight > 0 ? static_cast<double>(maxHeight) / source->height : 1.0});
  const int width = std::max(1, static_cast<int>(std::lround(source->width * scale)));
  const int height = std::max(1, static_cast<int>(std::lround(source->height * scale)));
  const ff::FramePtr image =
      convertFrame(context, *source, AV_PIX_FMT_BGRA, width, height, error, SWS_AREA | SWS_ACCURATE_RND);
  if (!image)
    return false;
  out.width = width;
  out.height = height;
  const size_t row = static_cast<size_t>(width) * 4;
  out.bgra.resize(row * static_cast<size_t>(height));
  for (int y = 0; y < height; y++) {
    uint8_t* target = out.bgra.data() + row * static_cast<size_t>(y);
    std::memcpy(target, image->data[0] + static_cast<ptrdiff_t>(y) * image->linesize[0], row);
    for (int x = 0; x < width; x++)
      target[x * 4 + 3] = 255;
  }
  return true;
}

} // namespace shard::media
