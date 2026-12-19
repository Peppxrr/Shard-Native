#include "encode/video_encoder.h"

#include "encode/surface_input.h"
#include "log.h"
#include "platform/platform.h"
#include "system_info.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}

#ifdef _WIN32
#include <windows.h>
#endif

namespace shard {

namespace {

// Clips start on a keyframe, so this bounds how much earlier than requested
// one begins.
constexpr int kKeyframeSeconds = 2;

using Options = std::vector<std::pair<std::string, std::string>>;

struct Attempt {
  SurfaceInput::Mode mode;
  int bFrames;
};

bool isVendor(const EncoderCatalogEntry& entry, const char* vendor) { return std::strcmp(entry.vendor, vendor) == 0; }
bool isCodec(const EncoderCatalogEntry& entry, const char* codec) { return std::strcmp(entry.codec, codec) == 0; }

// What to try, best first: zero-copy, then the same encoder fed from system
// memory.
std::vector<Attempt> attemptsFor(const EncoderCatalogEntry& entry, bool sameGpu)
{
  using Mode = SurfaceInput::Mode;
  if (!entry.hardware)
    return {{Mode::Readback, 2}};
  std::vector<Attempt> attempts;
  if (isVendor(entry, "nvidia")) {
#ifdef _WIN32
    constexpr bool kTakesTextures = true;
#else
    // NVENC wants CUDA memory there, and the copy into it goes through system
    // memory.
    constexpr bool kTakesTextures = false;
#endif
    // Older GPUs have no HEVC or AV1 B-frames.
    if (sameGpu && kTakesTextures)
      attempts = {{Mode::Texture, 2}, {Mode::Texture, 0}};
    attempts.push_back({Mode::Readback, 2});
    attempts.push_back({Mode::Readback, 0});
  } else {
    if (sameGpu)
      attempts.push_back({isVendor(entry, "intel") ? Mode::QsvMapped : Mode::Texture, 0});
    // VA-API encoders only take VA-API surfaces.
    attempts.push_back({isVendor(entry, "vaapi") ? Mode::Upload : Mode::Readback, 0});
  }
  return attempts;
}

// Constant bitrate, single pass, no lookahead or adaptive quantisation: the
// settings with the least GPU work, as in the old app.
Options optionsFor(const EncoderCatalogEntry& entry, const VideoEncodeSettings& settings)
{
  const char* profile = isCodec(entry, "h264") ? "high" : "main";
  if (std::strcmp(entry.ffmpeg, "libx264") == 0)
    return {{"preset", settings.x264Preset.empty() ? "veryfast" : settings.x264Preset},
            {"profile", "high"},
            {"b-pyramid", "none"},
            {"forced-idr", "1"}};
  if (std::strcmp(entry.ffmpeg, "libx265") == 0)
    return {{"preset", "veryfast"}, {"forced-idr", "1"}, {"x265-params", "b-pyramid=0:log-level=error"}};
  if (isVendor(entry, "nvidia")) {
    Options options{{"preset", "p3"},          {"tune", "ll"},          {"rc", "cbr"},
                    {"multipass", "disabled"}, {"rc-lookahead", "0"},   {"spatial-aq", "0"},
                    {"temporal-aq", "0"},      {"b_ref_mode", "disabled"}, {"forced-idr", "1"},
                    // Without this FFmpeg holds packets back until every surface is in use.
                    {"delay", "0"}};
    if (!isCodec(entry, "av1"))
      options.push_back({"profile", profile});
    return options;
  }
  if (isVendor(entry, "amd"))
    return {{"usage", "transcoding"},
            {"quality", isCodec(entry, "av1") ? "balanced" : "quality"},
            {"rc", "cbr"},
            {"profile", profile},
            {"forced_idr", "1"},
            {"async_depth", "2"}};
  if (isVendor(entry, "intel"))
    return {{"preset", "medium"}, {"profile", profile}, {"forced_idr", "1"}, {"async_depth", "2"}};
  return {{"rc_mode", "CBR"}, {"profile", profile}, {"async_depth", "2"}}; // VA-API
}

std::string avError(const char* what, int code)
{
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof(text));
  return std::string(what) + " failed: " + text;
}

std::shared_ptr<const uint8_t> shareBytes(const AVPacket* packet)
{
  AVPacket* owner = av_packet_clone(packet);
  if (!owner)
    return nullptr;
  return {owner->data, [owner](const uint8_t*) mutable { av_packet_free(&owner); }};
}

} // namespace

struct VideoEncoder::Codec {
  AVCodecContext* context = nullptr;
  AVPacket* packet = nullptr;
  std::unique_ptr<SurfaceInput> input;
  int reorder = 0; // frames a packet can be early in decode order

  struct Queued {
    SurfaceInput::Ticket ticket;
    int64_t tick = 0;
  };
  std::mutex mutex;
  std::condition_variable wake;
  std::deque<Queued> queue;

  ~Codec()
  {
    for (auto& entry : queue)
      input->discard(entry.ticket);
    av_packet_free(&packet);
    avcodec_free_context(&context); // returns its surfaces before the pool goes
  }
};

std::unique_ptr<VideoEncoder> VideoEncoder::open(gpu::Device& device, const EncoderCatalogEntry& entry,
                                                 const VideoEncodeSettings& settings, std::string& error)
{
  const AVCodec* codec = avcodec_find_encoder_by_name(entry.ffmpeg);
  if (!codec) {
    error = std::string(entry.ffmpeg) + " is not part of this FFmpeg build";
    return nullptr;
  }
  const std::string gpuVendor = gpuVendorName(device.adapter().vendorId);
  const bool sameGpu = gpuVendor == entry.vendor || isVendor(entry, "vaapi");
  const Options options = optionsFor(entry, settings);
  std::string firstError;
  for (const Attempt& attempt : attemptsFor(entry, sameGpu)) {
    std::string reason;
    auto state = std::make_unique<Codec>();
    state->input = SurfaceInput::create(device, attempt.mode, settings.width, settings.height, reason);
    if (!state->input) {
      if (firstError.empty())
        firstError = reason;
      continue;
    }
    AVCodecContext* context = state->context = avcodec_alloc_context3(codec);
    state->packet = av_packet_alloc();
    if (!context || !state->packet) {
      error = "out of memory";
      return nullptr;
    }
    const int64_t bitrate = static_cast<int64_t>(settings.bitrateKbps) * 1000;
    context->width = settings.width;
    context->height = settings.height;
    context->time_base = {1, settings.fps};
    context->framerate = {settings.fps, 1};
    context->sample_aspect_ratio = {1, 1};
    context->pix_fmt = static_cast<AVPixelFormat>(state->input->pixelFormat());
    if (std::strcmp(entry.ffmpeg, "libx265") == 0)
      context->pix_fmt = AV_PIX_FMT_YUV420P;
    if (AVBufferRef* frames = state->input->framesContext())
      context->hw_frames_ctx = av_buffer_ref(frames);
    context->bit_rate = context->rc_max_rate = bitrate;
    context->rc_buffer_size = static_cast<int>(std::min<int64_t>(bitrate, INT32_MAX)); // one second
    context->gop_size = settings.fps * kKeyframeSeconds;
    context->max_b_frames = attempt.bFrames;
    context->color_range = AVCOL_RANGE_MPEG;
    context->color_primaries = AVCOL_PRI_BT709;
    context->color_trc = AVCOL_TRC_BT709;
    context->colorspace = AVCOL_SPC_BT709;
    context->chroma_sample_location = AVCHROMA_LOC_LEFT;
    context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    context->thread_count = 0; // CPU encoders choose for themselves
    AVDictionary* dictionary = nullptr;
    for (const auto& [key, value] : options)
      av_dict_set(&dictionary, key.c_str(), value.c_str(), 0);
    const int code = avcodec_open2(context, codec, &dictionary);
    const AVDictionaryEntry* unused = nullptr;
    while (code >= 0 && (unused = av_dict_iterate(dictionary, unused)))
      logFormat("[encoder][warn] %s ignored option %s=%s", entry.ffmpeg, unused->key, unused->value);
    av_dict_free(&dictionary);
    if (code < 0) {
      if (firstError.empty())
        firstError = avError(entry.ffmpeg, code);
      continue;
    }

    std::unique_ptr<VideoEncoder> encoder(new VideoEncoder());
    encoder->zeroCopy_ = attempt.mode != SurfaceInput::Mode::Readback && attempt.mode != SurfaceInput::Mode::Upload;
    // AV1 packets are whole temporal units, always in display order.
    // B-frames are never references, so one frame is the deepest reordering;
    // some encoders report more.
    state->reorder = isCodec(entry, "av1") ? 0 : std::max(context->has_b_frames, context->max_b_frames > 0 ? 1 : 0);
    auto& stream = encoder->stream_;
    stream.codec = entry.codec;
    stream.encoderId = entry.id;
    stream.width = settings.width;
    stream.height = settings.height;
    stream.fps = settings.fps;
    stream.bitrateKbps = settings.bitrateKbps;
    if (context->extradata_size > 0)
      stream.extradata.assign(context->extradata, context->extradata + context->extradata_size);
    auto& json = encoder->settingsJson_;
    json = {{"ffmpeg", entry.ffmpeg},
            {"bitrate", settings.bitrateKbps},
            {"rate_control", "CBR"},
            {"keyint_sec", kKeyframeSeconds},
            {"bf", context->max_b_frames}};
    for (const auto& [key, value] : options)
      json[key] = value;
    encoder->codec_ = std::move(state);
    return encoder;
  }
  error = firstError;
  return nullptr;
}

bool VideoEncoder::probe(gpu::Device* device, const EncoderCatalogEntry& entry, std::string& reason)
{
  if (!device || !avcodec_find_encoder_by_name(entry.ffmpeg))
    return false;
  if (!entry.hardware)
    return true;
  if (!platform::gpuVendorPresent(entry.vendor))
    return false;
  VideoEncodeSettings settings;
  settings.width = 640;
  settings.height = 360;
  settings.bitrateKbps = 2000;
  return open(*device, entry, settings, reason) != nullptr;
}

VideoEncoder::~VideoEncoder() { stop(); }

void VideoEncoder::start(PacketHandler onPacket, FailureHandler onFailure)
{
  onPacket_ = std::move(onPacket);
  onFailure_ = std::move(onFailure);
  stop_.store(false);
  thread_ = std::thread([this] { run(); });
}

void VideoEncoder::stop()
{
  if (!thread_.joinable())
    return;
  {
    std::lock_guard<std::mutex> lock(codec_->mutex);
    stop_.store(true);
  }
  codec_->wake.notify_one();
  thread_.join();
}

bool VideoEncoder::acquireSurface(RenderTarget& target)
{
  return !failed_.load() && codec_->input->acquire(target);
}

void VideoEncoder::surfaceDrawn() { codec_->input->drawn(); }

void VideoEncoder::submitSurface(int64_t tick)
{
  {
    std::lock_guard<std::mutex> lock(codec_->mutex);
    codec_->queue.push_back({codec_->input->take(), tick});
  }
  codec_->wake.notify_one();
}

void VideoEncoder::run()
{
#ifdef _WIN32
  SetThreadDescription(GetCurrentThread(), L"shard video encoder");
  // Handing frames to a hardware encoder is a few microseconds of work that
  // must not wait behind a game's threads. CPU encoders do their work on their
  // own threads at normal priority.
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
  for (;;) {
    Codec::Queued item;
    {
      std::unique_lock<std::mutex> lock(codec_->mutex);
      codec_->wake.wait(lock, [&] { return stop_.load() || !codec_->queue.empty(); });
      if (stop_.load())
        return;
      item = std::move(codec_->queue.front());
      codec_->queue.pop_front();
    }
    if (failed_.load()) {
      codec_->input->discard(item.ticket);
      continue;
    }
    AVFrame* frame = codec_->input->frame(item.ticket, stop_);
    if (!frame && stop_.load())
      return;
    std::string error = frame ? std::string() : "the frame could not be read back from the GPU";
    if (!frame || !encode(frame, item.tick, error)) {
      failed_.store(true);
      logFormat("[encoder][error] %s failed: %s", stream_.encoderId.c_str(), error.c_str());
      onFailure_(error);
    }
    av_frame_free(&frame);
  }
}

bool VideoEncoder::encode(void* input, int64_t tick, std::string& error)
{
  auto* frame = static_cast<AVFrame*>(input);
  AVFrame* planar = nullptr;
  if (codec_->context->pix_fmt == AV_PIX_FMT_YUV420P && frame->format == AV_PIX_FMT_NV12) {
    planar = av_frame_alloc();
    planar->format = AV_PIX_FMT_YUV420P;
    planar->width = frame->width;
    planar->height = frame->height;
    if (av_frame_get_buffer(planar, 0) < 0) {
      av_frame_free(&planar);
      error = "out of memory";
      return false;
    }
    for (int y = 0; y < frame->height; ++y)
      std::memcpy(planar->data[0] + static_cast<ptrdiff_t>(y) * planar->linesize[0],
                  frame->data[0] + static_cast<ptrdiff_t>(y) * frame->linesize[0], static_cast<size_t>(frame->width));
    for (int y = 0; y < frame->height / 2; ++y) {
      const uint8_t* uv = frame->data[1] + static_cast<ptrdiff_t>(y) * frame->linesize[1];
      uint8_t* u = planar->data[1] + static_cast<ptrdiff_t>(y) * planar->linesize[1];
      uint8_t* v = planar->data[2] + static_cast<ptrdiff_t>(y) * planar->linesize[2];
      for (int x = 0; x < frame->width / 2; ++x) {
        u[x] = uv[2 * x];
        v[x] = uv[2 * x + 1];
      }
    }
    frame = planar;
  }

  frame->pts = tick;
  frame->duration = 1;
  // The encoder counts its keyframe interval in frames. Skipped frames stretch
  // that, so time decides here.
  const bool key = framesSent_ == 0 || keyframeWanted_.exchange(false) ||
                   tick - lastKeyTick_ >= static_cast<int64_t>(stream_.fps) * kKeyframeSeconds;
  frame->pict_type = key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
  if (key)
    lastKeyTick_ = tick;
  if (framesSent_++ == 0)
    firstTick_ = tick;
  inputTicks_.push_back(tick);

  int code = avcodec_send_frame(codec_->context, frame);
  if (code == AVERROR(EAGAIN)) {
    // Its output queue is full: empty it and try once more.
    if (!deliver(error)) {
      av_frame_free(&planar);
      return false;
    }
    code = avcodec_send_frame(codec_->context, frame);
  }
  av_frame_free(&planar);
  if (code < 0) {
    error = avError("sending a frame", code);
    return false;
  }
  return deliver(error);
}

bool VideoEncoder::deliver(std::string& error)
{
  for (;;) {
    AVPacket* packet = codec_->packet;
    const int code = avcodec_receive_packet(codec_->context, packet);
    if (code == AVERROR(EAGAIN) || code == AVERROR_EOF)
      return true;
    if (code < 0) {
      error = avError("receiving a packet", code);
      return false;
    }
    EncodedPacket out;
    out.kind = EncodedPacket::Kind::Video;
    out.keyframe = (packet->flags & AV_PKT_FLAG_KEY) != 0;
    out.pts = packet->pts;
    out.timebaseDen = stream_.fps;
    out.duration = 1;
    // Encoders derive dts by subtracting a constant from the input times, which
    // lands after pts when frames were skipped. The pts of the frame `reorder`
    // inputs earlier is always early enough.
    if (codec_->reorder == 0) {
      out.dts = out.pts;
    } else if (packets_ < codec_->reorder) {
      out.dts = firstTick_ - codec_->reorder + packets_;
    } else if (!inputTicks_.empty()) {
      out.dts = inputTicks_.front();
      inputTicks_.pop_front();
    }
    if (codec_->reorder == 0)
      inputTicks_.clear();
    if (packets_ > 0 && out.dts <= lastDts_)
      out.dts = lastDts_ + 1;
    if (out.dts > out.pts)
      logFormat("[encoder][warn] dts %lld after pts %lld", static_cast<long long>(out.dts),
                static_cast<long long>(out.pts));
    lastDts_ = out.dts;
    ++packets_;
    out.dtsUs = out.dts * 1000000 / stream_.fps;
    out.buffer.size = static_cast<size_t>(packet->size);
    out.buffer.data = shareBytes(packet);
    av_packet_unref(packet);
    if (!out.buffer.data) {
      error = "out of memory";
      return false;
    }
    onPacket_(out);
  }
}

} // namespace shard
