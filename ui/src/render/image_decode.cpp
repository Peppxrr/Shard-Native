#include "render/image_decode.h"

#include <SDL3/SDL_surface.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <utility>

namespace shard::ui {

namespace {

constexpr int64_t kMaxPixels = 100'000'000; // a 400 MB texture is nobody's thumbnail

struct FreeContext {
  void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
};
struct FreeFrame {
  void operator()(AVFrame* p) const { av_frame_free(&p); }
};
struct FreePacket {
  void operator()(AVPacket* p) const { av_packet_free(&p); }
};
struct FreeScaler {
  void operator()(SwsContext* p) const { sws_free_context(&p); }
};
using Frame = std::unique_ptr<AVFrame, FreeFrame>;

AVCodecID codecOf(const uint8_t* data, size_t size)
{
  auto starts = [&](const char* magic, size_t length, size_t at = 0) { return size >= at + length && std::memcmp(data + at, magic, length) == 0; };
  if (starts("\x89PNG", 4))
    return AV_CODEC_ID_PNG;
  if (starts("\xff\xd8\xff", 3))
    return AV_CODEC_ID_MJPEG;
  if (starts("RIFF", 4) && starts("WEBP", 4, 8))
    return AV_CODEC_ID_WEBP;
  if (starts("GIF8", 4))
    return AV_CODEC_ID_GIF;
  return AV_CODEC_ID_NONE;
}

struct Size {
  int width = 0, height = 0;
};

// From the start-of-frame segment, to know how much can be skipped.
Size jpegSize(const uint8_t* data, size_t size)
{
  size_t at = 2;
  while (at + 9 < size) {
    if (data[at] != 0xff)
      return {};
    const uint8_t marker = data[at + 1];
    if (marker == 0xff) {
      ++at;
      continue;
    }
    if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc)
      return {data[at + 7] << 8 | data[at + 8], data[at + 5] << 8 | data[at + 6]};
    at += 2 + static_cast<size_t>(data[at + 2] << 8 | data[at + 3]);
  }
  return {};
}

Size fitted(Size image, int boxWidth, int boxHeight, ImageFit fit)
{
  if (boxWidth <= 0 || boxHeight <= 0)
    return image;
  const double x = static_cast<double>(boxWidth) / image.width, y = static_cast<double>(boxHeight) / image.height;
  const double scale = std::min(1.0, fit == ImageFit::Cover ? std::max(x, y) : std::min(x, y));
  return {std::max(1, static_cast<int>(std::lround(image.width * scale))), std::max(1, static_cast<int>(std::lround(image.height * scale)))};
}

Frame decode(const uint8_t* data, size_t size, int boxWidth, int boxHeight, ImageFit fit)
{
  const AVCodec* codec = avcodec_find_decoder(codecOf(data, size));
  if (!codec || size > 512u << 20)
    return nullptr;
  const std::unique_ptr<AVCodecContext, FreeContext> context(avcodec_alloc_context3(codec));
  const std::unique_ptr<AVPacket, FreePacket> packet(av_packet_alloc());
  Frame frame(av_frame_alloc());
  if (!context || !packet || !frame)
    return nullptr;
  context->thread_count = 1;
  context->max_pixels = kMaxPixels;
  context->log_level_offset = AV_LOG_TRACE; // a damaged file is not worth a message
  if (codec->id == AV_CODEC_ID_MJPEG) {
    const Size full = jpegSize(data, size);
    const Size wanted = full.width > 0 && full.height > 0 ? fitted(full, boxWidth, boxHeight, fit) : full;
    while (context->lowres < codec->max_lowres && wanted.width <= full.width >> (context->lowres + 1) && wanted.height <= full.height >> (context->lowres + 1))
      ++context->lowres;
  }
  // The decoders read a little past the end; av_new_packet() leaves room.
  if (avcodec_open2(context.get(), codec, nullptr) < 0 || av_new_packet(packet.get(), static_cast<int>(size)) < 0)
    return nullptr;
  std::memcpy(packet->data, data, size);
  packet->flags |= AV_PKT_FLAG_KEY;
  if (avcodec_send_packet(context.get(), packet.get()) < 0)
    return nullptr;
  int result = avcodec_receive_frame(context.get(), frame.get());
  if (result == AVERROR(EAGAIN)) {
    avcodec_send_packet(context.get(), nullptr);
    result = avcodec_receive_frame(context.get(), frame.get());
  }
  if (result < 0 || frame->width <= 0 || frame->height <= 0)
    return nullptr;
  // Old names for full-range YUV, which swscale complains about.
  const std::pair<AVPixelFormat, AVPixelFormat> fullRange[] = {
      {AV_PIX_FMT_YUVJ420P, AV_PIX_FMT_YUV420P}, {AV_PIX_FMT_YUVJ422P, AV_PIX_FMT_YUV422P}, {AV_PIX_FMT_YUVJ444P, AV_PIX_FMT_YUV444P},
      {AV_PIX_FMT_YUVJ440P, AV_PIX_FMT_YUV440P}, {AV_PIX_FMT_YUVJ411P, AV_PIX_FMT_YUV411P}};
  for (const auto& [old, plain] : fullRange)
    if (frame->format == old) {
      frame->format = plain;
      frame->color_range = AVCOL_RANGE_JPEG;
    }
  return frame;
}

Frame convert(SwsContext* scaler, const AVFrame* source, Size size)
{
  Frame frame(av_frame_alloc());
  if (!frame)
    return nullptr;
  frame->format = AV_PIX_FMT_RGBA;
  frame->width = size.width;
  frame->height = size.height;
  frame->color_range = AVCOL_RANGE_JPEG;
  frame->colorspace = AVCOL_SPC_RGB;
  // Same primaries and transfer: a picture is shown as it is, not colour managed.
  frame->color_primaries = source->color_primaries;
  frame->color_trc = source->color_trc;
  return av_frame_get_buffer(frame.get(), 0) >= 0 && sws_scale_frame(scaler, frame.get(), source) >= 0 ? std::move(frame) : nullptr;
}

void premultiply(AVFrame& frame)
{
  for (int y = 0; y < frame.height; ++y) {
    uint8_t* p = frame.data[0] + static_cast<ptrdiff_t>(frame.linesize[0]) * y;
    for (int x = 0; x < frame.width; ++x, p += 4)
      if (const unsigned a = p[3]; a != 255)
        for (int c = 0; c < 3; ++c)
          p[c] = static_cast<uint8_t>((p[c] * a + 127) / 255);
  }
}

} // namespace

bool decodeImage(const void* data, size_t size, PixelImage& out, int boxWidth, int boxHeight, ImageFit fit)
{
  Frame frame = decode(static_cast<const uint8_t*>(data), size, boxWidth, boxHeight, fit);
  if (!frame)
    return false;
  const AVPixFmtDescriptor* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame->format));
  if (!format)
    return false;
  const bool alpha = format->flags & (AV_PIX_FMT_FLAG_ALPHA | AV_PIX_FMT_FLAG_PAL);
  const Size decoded{frame->width, frame->height};
  const Size target = fitted(decoded, boxWidth, boxHeight, fit);
  const bool scaled = target.width != decoded.width || target.height != decoded.height;

  const std::unique_ptr<SwsContext, FreeScaler> scaler(sws_alloc_context());
  if (!scaler)
    return false;
  scaler->flags = SWS_AREA | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT;
  scaler->threads = 1;
  // Scaling straight alpha would pull the invisible colour of transparent
  // pixels into the edges, so those are premultiplied first.
  Frame rgba = convert(scaler.get(), frame.get(), alpha && scaled ? decoded : target);
  if (rgba && alpha)
    premultiply(*rgba);
  if (rgba && alpha && scaled)
    rgba = convert(scaler.get(), rgba.get(), target);
  if (!rgba)
    return false;

  out.width = rgba->width;
  out.height = rgba->height;
  const size_t row = static_cast<size_t>(out.width) * 4;
  out.rgba.resize(row * static_cast<size_t>(out.height));
  for (int y = 0; y < out.height; ++y)
    std::memcpy(out.rgba.data() + row * static_cast<size_t>(y), rgba->data[0] + static_cast<ptrdiff_t>(rgba->linesize[0]) * y, row);
  return true;
}

bool encodePng(const std::string& path, const PixelImage& image)
{
  SDL_Surface* surface = SDL_CreateSurfaceFrom(image.width, image.height, SDL_PIXELFORMAT_RGBA32,
                                               const_cast<uint8_t*>(image.rgba.data()), image.width * 4);
  if (!surface)
    return false;
  const bool ok = SDL_SavePNG(surface, path.c_str());
  SDL_DestroySurface(surface);
  return ok;
}

} // namespace shard::ui
