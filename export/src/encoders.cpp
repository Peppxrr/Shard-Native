#include "encoders.h"

#include "hw_device.h"

#include <algorithm>
#include <cmath>
#include <future>

namespace shard::exporter {

namespace {

const ExportEncoderInfo kEncoders[] = {
    {"h264_nvenc", "NVIDIA NVENC H.264", "h264", "nvidia", true, false},
    {"hevc_nvenc", "NVIDIA NVENC HEVC", "hevc", "nvidia", true, false},
    {"av1_nvenc", "NVIDIA NVENC AV1", "av1", "nvidia", true, false},
    {"h264_amf", "AMD AMF H.264", "h264", "amd", true, false},
    {"hevc_amf", "AMD AMF HEVC", "hevc", "amd", true, false},
    {"av1_amf", "AMD AMF AV1", "av1", "amd", true, false},
    {"h264_qsv", "Intel Quick Sync H.264", "h264", "intel", true, false},
    {"hevc_qsv", "Intel Quick Sync HEVC", "hevc", "intel", true, false},
    {"av1_qsv", "Intel Quick Sync AV1", "av1", "intel", true, false},
    {"libx264", "x264 H.264 (CPU)", "h264", "cpu", false, false},
    {"libx265", "x265 HEVC (CPU)", "hevc", "cpu", false, false},
    {"libsvtav1", "SVT-AV1 (CPU)", "av1", "cpu", false, false},
};

// GPU vendors in system order: the main display's GPU first.
std::vector<std::string> gpuVendors()
{
  std::vector<std::string> vendors;
  for (const media::hw::Adapter& adapter : media::hw::adapters()) {
    if (!adapter.vendor.empty() && std::find(vendors.begin(), vendors.end(), adapter.vendor) == vendors.end())
      vendors.push_back(adapter.vendor);
  }
  return vendors;
}

using Options = std::vector<std::pair<std::string, std::string>>;

Options encoderOptions(const std::string& id, bool quality)
{
  const auto endsWith = [&](const char* suffix) { return id.ends_with(suffix); };
  if (endsWith("_nvenc"))
    return quality ? Options{{"preset", "p4"}, {"rc", "vbr"}, {"cq", "23"}}
                   : Options{{"preset", "p4"}, {"rc", "vbr"}};
  if (endsWith("_amf"))
    return quality ? Options{{"quality", "balanced"}, {"rc", "cqp"}, {"qp_i", "23"}, {"qp_p", "23"}, {"qp_b", "23"}}
                   : Options{{"quality", "balanced"}, {"rc", "vbr_peak"}};
  if (endsWith("_qsv"))
    return {{"preset", "medium"}};
  Options options{{"preset", id == "libsvtav1" ? "8" : "veryfast"}};
  // Capped constant quality, like on NVENC: the quality decides the size unless
  // the budget is lower, which saves most second attempts.
  if (quality)
    options.push_back({"crf", id == "libsvtav1" ? "30" : "23"});
  if (id == "libx265")
    options.push_back({"x265-params", "log-level=error"});
  return options;
}

} // namespace

const ExportEncoderInfo* findEncoder(const std::string& id)
{
  for (const ExportEncoderInfo& encoder : kEncoders) {
    if (encoder.id == id)
      return &encoder;
  }
  return nullptr;
}

bool encoderWorks(const std::string& id)
{
  VideoFormat format;
  // Hardware encoders refuse very small pictures.
  format.width = format.height = 256;
  format.frameRate = {30, 1};
  format.timeBase = {1, 30};
  VideoEncoder encoder;
  std::string error;
  const AVPixelFormat pixels = findEncoder(id) && findEncoder(id)->hardware ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P;
  if (!encoder.open(id, format, pixels, 1000, true, {}, {}, error))
    return false;
  ff::FramePtr frame = ff::makeFrame();
  frame->format = pixels;
  frame->width = format.width;
  frame->height = format.height;
  frame->pts = 0;
  if (av_frame_get_buffer(frame.get(), 0) < 0)
    return false;
  const ptrdiff_t strides[4] = {frame->linesize[0], frame->linesize[1], frame->linesize[2], frame->linesize[3]};
  av_image_fill_black(frame->data, strides, pixels, AVCOL_RANGE_MPEG, frame->width, frame->height);
  bool produced = false;
  const auto packet = [&](AVPacket&) { return produced = true; };
  return encoder.encode(frame.get(), packet, error) && encoder.encode(nullptr, packet, error) && produced;
}

std::vector<ExportEncoderInfo> detectEncoders()
{
  const std::vector<std::string> vendors = gpuVendors();
  // Side by side: one after the other takes seconds.
  std::vector<std::pair<const ExportEncoderInfo*, std::future<bool>>> probes;
  for (const ExportEncoderInfo& encoder : kEncoders) {
    if (encoder.hardware && std::find(vendors.begin(), vendors.end(), encoder.vendor) != vendors.end())
      probes.emplace_back(&encoder, std::async(std::launch::async, encoderWorks, encoder.id));
  }
  std::vector<ExportEncoderInfo> found;
  for (auto& [encoder, works] : probes) {
    if (works.get())
      found.push_back(*encoder);
  }
  const auto rank = [&](const ExportEncoderInfo& encoder) {
    return std::find(vendors.begin(), vendors.end(), encoder.vendor) - vendors.begin();
  };
  std::stable_sort(found.begin(), found.end(), [&](const ExportEncoderInfo& a, const ExportEncoderInfo& b) {
    return rank(a) < rank(b);
  });
  for (const ExportEncoderInfo& encoder : kEncoders) {
    if (!encoder.hardware)
      found.push_back(encoder);
  }
  const auto preferred =
      std::find_if(found.begin(), found.end(), [](const ExportEncoderInfo& encoder) { return encoder.codec == "h264"; });
  preferred->preferred = true; // libx264 at the latest
  return found;
}

std::vector<std::string> automaticEncoders()
{
  std::vector<std::string> ids;
  for (const std::string& vendor : gpuVendors()) {
    for (const ExportEncoderInfo& encoder : kEncoders) {
      if (encoder.vendor == vendor && encoder.codec == "h264")
        ids.push_back(encoder.id);
    }
  }
  ids.push_back("libx264");
  return ids;
}

bool VideoEncoder::open(const std::string& id, const VideoFormat& format, AVPixelFormat pixels, int bitrateKbps,
                        bool quality, const ff::BufferRef& frames, const Options& extra, std::string& error)
{
  ff::init();
  const AVCodec* codec = avcodec_find_encoder_by_name(id.c_str());
  context_.reset(codec ? avcodec_alloc_context3(codec) : nullptr);
  if (!context_) {
    error = "The encoder " + id + " is not part of this build";
    return false;
  }
  AVCodecContext& context = *context_;
  context.width = format.width;
  context.height = format.height;
  context.pix_fmt = pixels;
  context.time_base = format.timeBase;
  context.framerate = format.frameRate;
  context.sample_aspect_ratio = {1, 1};
  context.color_range = format.range;
  context.colorspace = format.space;
  context.color_primaries = format.primaries;
  context.color_trc = format.transfer;
  context.chroma_sample_location = format.chroma;
  context.flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  context.thread_count = 0;
  // SVT-AV1 refuses more than 100 Mbps, which only very short clips can afford.
  const int64_t rate = static_cast<int64_t>(id == "libsvtav1" ? std::min(bitrateKbps, 100'000) : bitrateKbps) * 1000;
  // AMF's and Quick Sync's constant quality modes take no limit.
  const bool capped = !quality || (!id.ends_with("_amf") && !id.ends_with("_qsv"));
  context.bit_rate = quality ? 0 : rate;
  if (capped) {
    context.rc_max_rate = rate;
    context.rc_buffer_size = static_cast<int>(std::min<int64_t>(rate * 2, INT_MAX));
  }
  if (quality && id.ends_with("_qsv"))
    context.global_quality = 23;
  if (frames) {
    context.hw_frames_ctx = frames.newRef();
    context.hw_device_ctx = av_buffer_ref(reinterpret_cast<AVHWFramesContext*>(frames.get()->data)->device_ref);
  }

  AVDictionary* options = nullptr;
  for (const auto& [name, value] : encoderOptions(id, quality))
    av_dict_set(&options, name.c_str(), value.c_str(), 0);
  for (const auto& [name, value] : extra)
    av_dict_set(&options, name.c_str(), value.c_str(), 0);
  const int result = avcodec_open2(context_.get(), codec, &options);
  const AVDictionaryEntry* unknown = av_dict_iterate(options, nullptr);
  if (result >= 0 && unknown)
    ff::log("[shard-export] " + id + " does not know the option " + unknown->key);
  av_dict_free(&options);
  if (result < 0) {
    error = "Could not start the encoder " + id + ": " + ff::errorText(result);
    context_.reset();
    return false;
  }
  return true;
}

bool VideoEncoder::encode(const AVFrame* frame, const std::function<bool(AVPacket&)>& onPacket, std::string& error)
{
  ff::PacketPtr packet = ff::makePacket();
  const auto receive = [&]() -> int {
    for (;;) {
      const int result = avcodec_receive_packet(context_.get(), packet.get());
      if (result < 0)
        return result;
      const bool more = onPacket(*packet);
      av_packet_unref(packet.get());
      if (!more)
        return AVERROR_EXIT;
    }
  };
  int result = avcodec_send_frame(context_.get(), frame);
  if (result == AVERROR(EAGAIN)) {
    result = receive();
    if (result == AVERROR(EAGAIN))
      result = avcodec_send_frame(context_.get(), frame);
  }
  if (result >= 0)
    result = receive();
  if (result == AVERROR(EAGAIN) || result == AVERROR_EOF || result == AVERROR_EXIT)
    return true;
  error = std::string("The encoder ") + context_->codec->name + " failed: " + ff::errorText(result);
  return false;
}

Size pickResolution(const std::string& mode, Size source)
{
  double height = source.height;
  if (mode.size() > 1 && mode.back() == 'p' &&
      std::all_of(mode.begin(), mode.end() - 1, [](char c) { return c >= '0' && c <= '9'; }))
    height = std::max(2, std::atoi(mode.c_str()));
  const double scale = std::min(1.0, height / source.height);
  const auto even = [](double value) { return std::max(2, static_cast<int>(std::floor(value / 2 + 1e-9)) * 2); };
  return {even(source.width * scale), even(source.height * scale)};
}

} // namespace shard::exporter
