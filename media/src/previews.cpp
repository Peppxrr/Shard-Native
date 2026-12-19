// Stills: library thumbnails, hover scrubbing and the editor's filmstrip.
#include "shard/media/previews.h"

#include "ff.h"
#include "pixels.h"
#include "video_reader.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <random>
#include <thread>

namespace shard::media {

namespace {

// Pictures this small hide what deblocking would add.
constexpr int kDraftHeight = 480;

VideoReaderOptions stillOptions(int maxHeight)
{
  VideoReaderOptions options;
  // Previews are background work next to a running game. A few threads make
  // one exact seek quick without taking every core.
  options.threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency() / 4, 1u, 4u));
  options.draft = maxHeight > 0 && maxHeight <= kDraftHeight;
  return options;
}

// Near the end of the file there may be nothing left to decode; show the last
// picture that exists.
double clampToFile(const VideoReader& reader, double seconds)
{
  const double last = std::max(0.0, reader.duration() - reader.frameDuration());
  return std::clamp(std::isfinite(seconds) ? seconds : 0.0, 0.0, last);
}

struct MemoryFile {
  std::vector<uint8_t> bytes;

  bool read(const std::string& path)
  {
    std::ifstream file(pathFromUtf8(path), std::ios::binary | std::ios::ate);
    if (!file)
      return false;
    const std::streamoff size = file.tellg();
    if (size <= 0 || size > 256 * 1024 * 1024)
      return false;
    bytes.resize(static_cast<size_t>(size) + AV_INPUT_BUFFER_PADDING_SIZE);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    return file.good();
  }
  size_t size() const { return bytes.size() - AV_INPUT_BUFFER_PADDING_SIZE; }
};

} // namespace

bool extractFrame(const std::string& path, double sec, int maxWidth, int maxHeight, Image& out, std::string& error,
                  const CancelFn& cancelled)
{
  bool found = false;
  return extractFrames(path, {sec}, maxWidth, maxHeight,
                       [&](size_t, Image&& image) {
                         out = std::move(image);
                         found = true;
                       },
                       error, cancelled) &&
         found;
}

bool extractFrames(const std::string& path, const std::vector<double>& secs, int maxWidth, int maxHeight,
                   const std::function<void(size_t, Image&&)>& onFrame, std::string& error, const CancelFn& cancelled)
{
  const auto stopped = [&] { return cancelled && cancelled(); };
  VideoReader reader;
  if (!reader.open(path, stillOptions(maxHeight), error))
    return false;
  ff::SwsPtr scaler;
  ff::FramePtr shown;
  double shownAt = -1;
  for (size_t i = 0; i < secs.size(); i++) {
    if (stopped()) {
      error = "Cancelled";
      return false;
    }
    const double wanted = clampToFile(reader, secs[i]);
    // A filmstrip cell stands for the whole stretch up to its neighbours. A
    // keyframe inside that stretch serves as well and decodes alone, where an
    // exact frame can cost a whole group of pictures.
    double keyframe = -1;
    if (secs.size() > 1) {
      const double before = i > 0 ? secs[i] - secs[i - 1] : secs[i + 1] - secs[i];
      const double after = i + 1 < secs.size() ? secs[i + 1] - secs[i] : before;
      const double previous = reader.keyframeBefore(wanted);
      const double next = reader.keyframeAfter(wanted);
      if (previous >= 0 || next >= 0) {
        keyframe = previous < 0 || (next >= 0 && next - wanted < wanted - previous) ? next : previous;
        if (std::abs(keyframe - wanted) > std::min(before, after) * 0.45)
          keyframe = -1;
      }
    }
    const bool repeated = shown && wanted >= shownAt && wanted < shownAt + reader.frameDuration() * 0.9;
    if (!repeated) {
      ff::FramePtr frame;
      VideoReader::Result result = VideoReader::Result::Error;
      // A truncated recording ends before its duration says. Step back until
      // something decodes.
      for (double at = wanted;; at = std::max(0.0, at - 1)) {
        if (!(keyframe >= 0 ? reader.seekKeyframe(keyframe) : reader.seek(at))) {
          error = reader.error();
          return false;
        }
        keyframe = -1;
        result = reader.next(frame, stopped);
        if (result != VideoReader::Result::End || at <= 0)
          break;
      }
      if (stopped()) {
        error = "Cancelled";
        return false;
      }
      if (result != VideoReader::Result::Frame) {
        error = reader.error().empty() ? "No picture could be decoded" : reader.error();
        return false;
      }
      shown = std::move(frame);
      shownAt = reader.seconds(*shown);
    }
    Image image;
    if (!frameToImage(scaler, *shown, maxWidth, maxHeight, image, error))
      return false;
    onFrame(i, std::move(image));
  }
  return true;
}

bool writeJpeg(const Image& image, const std::string& path, int quality, std::string& error)
{
  ff::init();
  if (image.width <= 0 || image.height <= 0 ||
      image.bgra.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * 4) {
    error = "The picture is empty";
    return false;
  }
  ff::FramePtr source = ff::makeFrame();
  source->format = AV_PIX_FMT_BGRA;
  source->width = image.width;
  source->height = image.height;
  source->colorspace = AVCOL_SPC_RGB;
  source->color_range = AVCOL_RANGE_JPEG;
  if (av_frame_get_buffer(source.get(), 0) < 0) {
    error = "Out of memory";
    return false;
  }
  av_image_copy_plane(source->data[0], source->linesize[0], image.bgra.data(), image.width * 4, image.width * 4,
                      image.height);

  // JFIF is always BT.601, full range.
  ff::SwsPtr scaler(sws_alloc_context());
  ff::FramePtr picture = ff::makeFrame();
  picture->format = AV_PIX_FMT_YUV420P;
  picture->width = image.width;
  picture->height = image.height;
  picture->colorspace = AVCOL_SPC_SMPTE170M;
  picture->color_range = AVCOL_RANGE_JPEG;
  if (!scaler || av_frame_get_buffer(picture.get(), 0) < 0 ||
      sws_scale_frame(scaler.get(), picture.get(), source.get()) < 0) {
    error = "Could not convert the picture";
    return false;
  }

  const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
  ff::CodecPtr encoder(codec ? avcodec_alloc_context3(codec) : nullptr);
  ff::PacketPtr packet = ff::makePacket();
  if (!encoder || !packet) {
    error = "No JPEG encoder";
    return false;
  }
  encoder->width = image.width;
  encoder->height = image.height;
  encoder->pix_fmt = AV_PIX_FMT_YUV420P;
  encoder->color_range = AVCOL_RANGE_JPEG;
  encoder->colorspace = AVCOL_SPC_SMPTE170M;
  encoder->time_base = {1, 25};
  encoder->thread_count = 1;
  // The usual 1..100 JPEG quality on FFmpeg's quantiser scale, where 8 is the
  // standard tables unchanged (quality 50).
  quality = std::clamp(quality, 1, 100);
  const double scale = quality >= 50 ? 0.16 * (100 - quality) : 400.0 / quality;
  const int quantiser = std::clamp(static_cast<int>(std::lround(scale)), 1, 31);
  encoder->qmin = 1;
  encoder->qmax = 31;
  encoder->flags |= AV_CODEC_FLAG_QSCALE;
  encoder->global_quality = FF_QP2LAMBDA * quantiser;
  picture->quality = encoder->global_quality;
  picture->pts = 0;
  int result = avcodec_open2(encoder.get(), codec, nullptr);
  if (result >= 0)
    result = avcodec_send_frame(encoder.get(), picture.get());
  if (result >= 0)
    result = avcodec_receive_packet(encoder.get(), packet.get());
  if (result < 0) {
    error = "Could not encode the picture: " + ff::errorText(result);
    return false;
  }

  // Readers treat any existing file as a finished cache entry, so it must
  // appear complete or not at all.
  namespace fs = std::filesystem;
  const fs::path target = pathFromUtf8(path);
  fs::path temporary = target;
  temporary += "." + std::to_string(std::random_device{}()) + ".tmp";
  std::error_code ec;
  fs::create_directories(target.parent_path(), ec);
  {
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(packet->data), packet->size);
    file.close();
    if (!file) {
      error = "Could not write the picture";
      fs::remove(temporary, ec);
      return false;
    }
  }
  fs::rename(temporary, target, ec);
  if (ec) {
    error = "Could not write the picture: " + ec.message();
    std::error_code ignored;
    fs::remove(temporary, ignored);
    return false;
  }
  return true;
}

bool readImage(const std::string& path, Image& out, std::string& error)
{
  ff::init();
  MemoryFile file;
  if (!file.read(path)) {
    error = "Could not read the picture";
    return false;
  }
  const std::vector<uint8_t>& bytes = file.bytes;
  AVCodecID id = AV_CODEC_ID_NONE;
  if (file.size() > 3 && bytes[0] == 0xff && bytes[1] == 0xd8)
    id = AV_CODEC_ID_MJPEG;
  else if (file.size() > 8 && bytes[0] == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G')
    id = AV_CODEC_ID_PNG;
  const AVCodec* codec = avcodec_find_decoder(id);
  ff::CodecPtr decoder(codec ? avcodec_alloc_context3(codec) : nullptr);
  ff::PacketPtr packet = ff::makePacket();
  ff::FramePtr frame = ff::makeFrame();
  if (!decoder || !packet || !frame) {
    error = "Not a JPEG or PNG picture";
    return false;
  }
  decoder->thread_count = 1;
  packet->data = file.bytes.data();
  packet->size = static_cast<int>(file.size());
  int result = avcodec_open2(decoder.get(), codec, nullptr);
  if (result >= 0)
    result = avcodec_send_packet(decoder.get(), packet.get());
  if (result >= 0)
    result = avcodec_send_packet(decoder.get(), nullptr);
  if (result >= 0)
    result = avcodec_receive_frame(decoder.get(), frame.get());
  if (result < 0) {
    error = "Could not decode the picture: " + ff::errorText(result);
    return false;
  }
  if (id == AV_CODEC_ID_MJPEG) {
    frame->colorspace = AVCOL_SPC_SMPTE170M;
    frame->color_range = AVCOL_RANGE_JPEG;
  }
  ff::SwsPtr scaler;
  return frameToImage(scaler, *frame, 0, 0, out, error);
}

} // namespace shard::media
