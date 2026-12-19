#include "video_reader.h"

#include "hw_device.h"

#include <algorithm>
#include <limits>

namespace shard::media {

namespace {

// Container timestamps are rounded (Matroska to a millisecond), so a time
// computed as n / fps may fall just before frame n.
constexpr double kTimestampSlackSec = 0.002;
// Packets read to find the exact target frame; far beyond any real GOP.
constexpr size_t kMaxReadAhead = 3000;
constexpr int kMaxConsecutiveErrors = 60;

int64_t packetPts(const AVPacket& packet) { return packet.pts != AV_NOPTS_VALUE ? packet.pts : packet.dts; }
int64_t packetDts(const AVPacket& packet) { return packet.dts != AV_NOPTS_VALUE ? packet.dts : packet.pts; }

} // namespace

bool VideoReader::open(const std::string& path, VideoReaderOptions options, std::string& error)
{
  options_ = std::move(options);
  input_ = ff::openInput(path, error);
  if (!input_)
    return false;
  const int index = ff::videoStreamIndex(input_.get());
  if (index < 0) {
    error = "The file has no video";
    return false;
  }
  for (unsigned i = 0; i < input_->nb_streams; i++)
    input_->streams[i]->discard = static_cast<int>(i) == index ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  stream_ = input_->streams[index];
  start_ = ff::startOffset(input_.get(), stream_);
  frameRate_ = ff::frameRate(input_.get(), stream_);
  frameDuration_ = 1.0 / av_q2d(frameRate_);
  duration_ = ff::durationSeconds(input_.get());
  if (options_.device && openDecoder(true, error))
    return true;
  return openDecoder(false, error);
}

bool VideoReader::openDecoder(bool hardware, std::string& error)
{
  const AVCodecID id = stream_->codecpar->codec_id;
  const AVCodec* codec = nullptr;
  // libdav1d is FFmpeg's default for AV1 and ignores hardware devices; the
  // native decoder is the one that uses them.
  if (hardware && id == AV_CODEC_ID_AV1)
    codec = avcodec_find_decoder_by_name("av1");
  if (!codec)
    codec = avcodec_find_decoder(id);
  if (!codec) {
    error = std::string("No decoder for ") + avcodec_get_name(id);
    return false;
  }
  if (hardware) {
    const AVPixelFormat wanted = hw::pixelFormat(options_.device);
    bool supported = false;
    for (int i = 0; const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i); i++)
      supported |= config->pix_fmt == wanted && (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX);
    if (!supported) {
      error = std::string("No hardware decoding for ") + avcodec_get_name(id);
      return false;
    }
  }
  ff::CodecPtr context(avcodec_alloc_context3(codec));
  if (!context || avcodec_parameters_to_context(context.get(), stream_->codecpar) < 0) {
    error = "Out of memory";
    return false;
  }
  context->pkt_timebase = stream_->time_base;
  context->opaque = this;
  if (hardware) {
    context->hw_device_ctx = options_.device.newRef();
    context->get_format = chooseFormat;
    context->thread_count = 1;
  } else {
    context->thread_count = options_.threads;
    if (options_.draft)
      context->skip_loop_filter = AVDISCARD_ALL;
  }
  poolRefused_ = false;
  if (const int result = avcodec_open2(context.get(), codec, nullptr); result < 0) {
    error = std::string("Could not start the ") + codec->name + " decoder: " + ff::errorText(result);
    return false;
  }
  decoder_ = std::move(context);
  hardware_ = hardware;
  consecutiveErrors_ = 0;
  draining_ = false;
  inDecoder_.clear();
  return true;
}

AVPixelFormat VideoReader::chooseFormat(AVCodecContext* context, const AVPixelFormat* formats)
{
  auto* self = static_cast<VideoReader*>(context->opaque);
  const AVPixelFormat wanted = hw::pixelFormat(self->options_.device);
  for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; format++) {
    if (*format == wanted && self->setUpPool(context, wanted))
      return wanted;
  }
  // Decoding in software on the one thread set up for hardware would be far
  // too slow. Fail instead; step() reopens a proper software decoder.
  self->poolRefused_ = true;
  return AV_PIX_FMT_NONE;
}

bool VideoReader::setUpPool(AVCodecContext* context, AVPixelFormat format)
{
  AVBufferRef* raw = nullptr;
  if (avcodec_get_hw_frames_parameters(context, context->hw_device_ctx, format, &raw) < 0)
    return false;
  ff::BufferRef ref(raw);
  auto* pool = reinterpret_cast<AVHWFramesContext*>(raw->data);
  // D3D11 decoders need one fixed texture array. Frames the caller holds come
  // on top of what the codec may keep as references.
  if (pool->initial_pool_size > 0)
    pool->initial_pool_size += options_.heldFrames;
  hw::preparePool(pool, options_.sampled);
  if (av_hwframe_ctx_init(raw) < 0)
    return false;
  av_buffer_unref(&context->hw_frames_ctx);
  context->hw_frames_ctx = ref.newRef();
  return context->hw_frames_ctx != nullptr;
}

double VideoReader::seconds(int64_t pts) const
{
  return static_cast<double>(pts - start_) * av_q2d(stream_->time_base);
}

int64_t VideoReader::toPts(double seconds) const
{
  return start_ + static_cast<int64_t>(std::floor(seconds / av_q2d(stream_->time_base) + 0.5));
}

double VideoReader::keyframeBefore(double at) const
{
  const AVIndexEntry* entry =
      avformat_index_get_entry_from_timestamp(stream_, toPts(at + kTimestampSlackSec), AVSEEK_FLAG_BACKWARD);
  return entry ? seconds(entry->timestamp) : -1;
}

double VideoReader::keyframeAfter(double at) const
{
  const AVIndexEntry* entry = avformat_index_get_entry_from_timestamp(stream_, toPts(at + kTimestampSlackSec), 0);
  return entry ? seconds(entry->timestamp) : -1;
}

std::string VideoReader::decoderName() const
{
  if (!stream_)
    return "";
  return std::string(avcodec_get_name(stream_->codecpar->codec_id)) + " " +
         (hardware_ ? hw::deviceName(options_.device) : "software");
}

bool VideoReader::readPacket()
{
  while (!demuxEnd_) {
    ff::PacketPtr packet = ff::makePacket();
    if (!packet)
      return false;
    const int result = av_read_frame(input_.get(), packet.get());
    if (result < 0) {
      if (result != AVERROR_EOF)
        ff::log("[media] read error: " + ff::errorText(result));
      demuxEnd_ = true;
      return false;
    }
    if (packet->stream_index != stream_->index)
      continue;
    lastReadDts_ = packetDts(*packet);
    queue_.push_back(std::move(packet));
    return true;
  }
  return false;
}

// Once a packet with a later dts was read, every frame up to `pts` is known:
// nothing is shown before it is decoded.
void VideoReader::readPast(int64_t pts)
{
  while (queue_.size() < kMaxReadAhead && (lastReadDts_ == AV_NOPTS_VALUE || lastReadDts_ <= pts)) {
    if (!readPacket())
      return;
  }
}

bool VideoReader::reposition(int64_t pts)
{
  int64_t wanted = pts;
  int64_t previousDts = AV_NOPTS_VALUE;
  // Containers index by dts, and a keyframe's pts can be later than its dts.
  // Step back until the run starts at or before the wanted frame.
  for (int attempt = 0; attempt < 8; attempt++) {
    int result = av_seek_frame(input_.get(), stream_->index, wanted, AVSEEK_FLAG_BACKWARD);
    if (result < 0)
      result = av_seek_frame(input_.get(), stream_->index, start_, AVSEEK_FLAG_BACKWARD);
    if (result < 0) {
      error_ = "Could not seek: " + ff::errorText(result);
      return false;
    }
    demuxerSeeks_++;
    queue_.clear();
    demuxEnd_ = false;
    lastReadDts_ = AV_NOPTS_VALUE;
    if (!readPacket())
      break;
    const AVPacket& first = *queue_.front();
    if (packetPts(first) <= pts || packetDts(first) == previousDts)
      break;
    previousDts = packetDts(first);
    wanted = std::min(wanted, previousDts) - 1;
  }
  restartDecoder();
  return true;
}

void VideoReader::restartDecoder()
{
  avcodec_flush_buffers(decoder_.get());
  draining_ = false;
  inDecoder_.clear();
  lastPts_ = AV_NOPTS_VALUE;
  target_ = AV_NOPTS_VALUE;
  firstPts_ = queue_.empty() ? AV_NOPTS_VALUE : packetPts(*queue_.front());
  positioned_ = true;
}

bool VideoReader::seekKeyframe(double at)
{
  // The index holds decoding times, but demuxers may compare presentation
  // times, which lie up to the reordering delay later.
  const int64_t wanted = toPts(at + 3 * frameDuration_);
  const int result = av_seek_frame(input_.get(), stream_->index, wanted, AVSEEK_FLAG_BACKWARD);
  if (result < 0) {
    error_ = "Could not seek: " + ff::errorText(result);
    return false;
  }
  demuxerSeeks_++;
  queue_.clear();
  demuxEnd_ = false;
  lastReadDts_ = AV_NOPTS_VALUE;
  readPacket();
  restartDecoder();
  return true;
}

bool VideoReader::seek(double seconds) { return seekTo(toPts(std::max(0.0, seconds) + kTimestampSlackSec)); }

bool VideoReader::seekTo(int64_t pts)
{
  bool onward = positioned_ && !draining_ && firstPts_ != AV_NOPTS_VALUE && pts >= firstPts_ &&
                (lastPts_ == AV_NOPTS_VALUE || pts > lastPts_);
  if (onward) {
    // A keyframe between here and there is the cheaper start.
    const AVIndexEntry* entry = avformat_index_get_entry_from_timestamp(stream_, pts, AVSEEK_FLAG_BACKWARD);
    onward = !entry || lastReadDts_ == AV_NOPTS_VALUE || entry->timestamp <= lastReadDts_;
  }
  int64_t best = AV_NOPTS_VALUE;
  const auto findTarget = [&] {
    readPast(pts);
    best = AV_NOPTS_VALUE;
    const auto consider = [&](int64_t candidate) {
      if (candidate <= pts && (lastPts_ == AV_NOPTS_VALUE || candidate > lastPts_) &&
          (best == AV_NOPTS_VALUE || candidate > best))
        best = candidate;
    };
    for (const int64_t candidate : inDecoder_)
      consider(candidate);
    for (const auto& packet : queue_)
      consider(packetPts(*packet));
    return best != AV_NOPTS_VALUE;
  };
  if (!onward || !findTarget()) {
    if (!reposition(pts))
      return false;
    if (!findTarget()) {
      // Before the first frame: show that one.
      for (const auto& packet : queue_) {
        if (best == AV_NOPTS_VALUE || packetPts(*packet) < best)
          best = packetPts(*packet);
      }
    }
  }
  // The read-ahead may itself contain a later keyframe to start from.
  for (size_t i = queue_.size(); i-- > 0;) {
    if (!(queue_[i]->flags & AV_PKT_FLAG_KEY) || packetPts(*queue_[i]) > pts)
      continue;
    if (i > 0 || !inDecoder_.empty()) {
      queue_.erase(queue_.begin(), queue_.begin() + static_cast<ptrdiff_t>(i));
      restartDecoder();
    }
    break;
  }
  target_ = best;
  return true;
}

bool VideoReader::fallBackToSoftware(const std::string& reason)
{
  ff::log("[media] hardware decoding failed, continuing in software: " + reason);
  // Frames up to lastPts_ were already handed out.
  const bool hadTarget = target_ != AV_NOPTS_VALUE;
  const int64_t resume = hadTarget ? target_ : lastPts_;
  if (!openDecoder(false, error_))
    return false;
  positioned_ = false;
  lastPts_ = AV_NOPTS_VALUE;
  const int64_t from = resume != AV_NOPTS_VALUE ? resume : start_;
  if (!seekTo(from))
    return false;
  if (!hadTarget && resume != AV_NOPTS_VALUE)
    target_ = resume + 1;
  return true;
}

VideoReader::Result VideoReader::step(ff::FramePtr& out)
{
  if (!positioned_ && !seekTo(start_))
    return Result::Error;
  ff::FramePtr frame = ff::makeFrame();
  if (!frame)
    return Result::Error;
  int result = avcodec_receive_frame(decoder_.get(), frame.get());
  if (result == AVERROR_EOF)
    return Result::End;
  if (result == 0) {
    consecutiveErrors_ = 0;
    framesDecoded_++;
    int64_t pts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
    if (pts == AV_NOPTS_VALUE)
      pts = lastPts_ == AV_NOPTS_VALUE ? start_ : lastPts_ + std::max<int64_t>(1, toPts(frameDuration_) - start_);
    frame->pts = pts;
    frame->time_base = stream_->time_base;
    std::erase_if(inDecoder_, [&](int64_t sent) { return sent <= pts; });
    lastPts_ = pts;
    out = std::move(frame);
    if (target_ != AV_NOPTS_VALUE && pts < target_)
      return Result::Skipped;
    target_ = AV_NOPTS_VALUE;
    return Result::Frame;
  }
  if (result == AVERROR(EAGAIN)) {
    if (queue_.empty() && !readPacket()) {
      draining_ = true;
      avcodec_send_packet(decoder_.get(), nullptr);
      return Result::Again;
    }
    AVPacket& packet = *queue_.front();
    // On the way to a target nothing depends on non-reference frames.
    const int64_t pts = packetPts(packet);
    decoder_->skip_frame = target_ != AV_NOPTS_VALUE && pts < target_ ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    result = avcodec_send_packet(decoder_.get(), &packet);
    if (result == AVERROR(EAGAIN))
      return Result::Again;
    inDecoder_.push_back(pts);
    queue_.pop_front();
    if (result >= 0)
      return Result::Again;
  }
  // Damaged packets are common at the end of interrupted recordings: carry on
  // with the next one. A refused or lost GPU device is not recoverable.
  consecutiveErrors_++;
  if (hardware_ && (poolRefused_ || result != AVERROR_INVALIDDATA || consecutiveErrors_ > 3)) {
    if (fallBackToSoftware(ff::errorText(result)))
      return Result::Again;
    return Result::Error;
  }
  if (consecutiveErrors_ <= kMaxConsecutiveErrors)
    return Result::Again;
  error_ = "The video could not be decoded: " + ff::errorText(result);
  return Result::Error;
}

} // namespace shard::media
