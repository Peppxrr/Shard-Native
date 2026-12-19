#include "splice.h"

#include "pixels.h"
#include "shard/media/previews.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>
#include <limits>

namespace shard::exporter {

namespace {

constexpr int64_t kToTheEnd = std::numeric_limits<int64_t>::max();
// Below this share of copied pictures a hardware encoder is as fast and the
// file comes out smaller.
constexpr double kMinCopiedShare = 0.3;
// The encoded pictures are a fraction of a second between untouched ones, so
// quality counts and size does not.
constexpr const char* kEncodedQuality = "17";
constexpr size_t kMaxVerifiedJoints = 8;
// The pieces between keyframes are short. More threads than this keep a
// picture per thread in flight, which costs hundreds of megabytes at 1080p
// and gains nothing here.
constexpr int kDecodeThreads = 4;
constexpr const char* kEncodeThreads = "8";

// The type of the first picture unit in an MP4 sample.
int firstPictureType(const AVPacket& packet, AVCodecID codec)
{
  const h264::Bytes data(packet.data, static_cast<size_t>(packet.size));
  for (const h264::Bytes unit : h264::splitLengthPrefixed(data)) {
    const int type = codec == AV_CODEC_ID_H264 ? h264::unitType(unit) : (unit[0] >> 1) & 0x3f;
    if (codec == AV_CODEC_ID_H264 ? type >= h264::kSlice && type <= h264::kIdrSlice : type < 32)
      return type;
  }
  return -1;
}

bool standsAlone(const AVPacket& packet, AVCodecID codec)
{
  if (!(packet.flags & AV_PKT_FLAG_KEY) || (packet.flags & AV_PKT_FLAG_DISCARD))
    return false;
  switch (codec) {
  case AV_CODEC_ID_H264: return firstPictureType(packet, codec) == h264::kIdrSlice;
  case AV_CODEC_ID_HEVC: {
    // IDR_W_RADL and IDR_N_LP. Pictures after a CRA may refer to before it.
    const int type = firstPictureType(packet, codec);
    return type == 19 || type == 20;
  }
  case AV_CODEC_ID_AV1: return true;
  default: return false;
  }
}

const char* x264Profile(int profile)
{
  switch (profile) {
  case AV_PROFILE_H264_BASELINE:
  case AV_PROFILE_H264_CONSTRAINED_BASELINE: return "baseline";
  case AV_PROFILE_H264_MAIN: return "main";
  case AV_PROFILE_H264_HIGH: return "high";
  default: return nullptr;
  }
}

} // namespace

bool Splicer::copiesOnly() const
{
  return std::all_of(parts_.begin(), parts_.end(), [](const SplicePart& part) { return part.copy; });
}

bool Splicer::plan(const SpliceJob& job, std::string& error)
{
  job_ = job;
  input_ = ff::openInput(job.input, error);
  if (!input_ || !reader_.open(job.input, media::VideoReaderOptions{.threads = kDecodeThreads}, error))
    return false;
  const int index = ff::videoStreamIndex(input_.get());
  stream_ = input_->streams[index];
  for (unsigned i = 0; i < input_->nb_streams; i++)
    input_->streams[i]->discard = static_cast<int>(i) == index ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  start_ = ff::startOffset(input_.get(), stream_);
  frameDuration_ = std::max<int64_t>(1, std::llround(reader_.frameDuration() / av_q2d(stream_->time_base)));
  const AVCodecParameters& video = *stream_->codecpar;
  const AVRational aspect = video.sample_aspect_ratio;
  if ((video.codec_id != AV_CODEC_ID_H264 && video.codec_id != AV_CODEC_ID_HEVC && video.codec_id != AV_CODEC_ID_AV1) ||
      video.extradata_size < 4 || video.extradata[0] == 0) {
    error = "this kind of video stream is not copied";
    return false;
  }
  if ((aspect.num > 0 && aspect.num != aspect.den) ||
      (video.field_order != AV_FIELD_UNKNOWN && video.field_order != AV_FIELD_PROGRESSIVE)) {
    error = "unusual picture format";
    return false;
  }
  for (const media::TimelinePiece& piece : job_.pieces) {
    if (piece.gap) {
      error = "the timeline has gaps";
      return false;
    }
    if (!planPiece(piece, error))
      return false;
  }
  double copied = 0, total = 0;
  for (const SplicePart& part : parts_) {
    const int64_t end = part.end == kToTheEnd ? start_ + std::llround(reader_.duration() / av_q2d(stream_->time_base))
                                              : part.end;
    total += static_cast<double>(end - part.first);
    if (part.copy)
      copied += static_cast<double>(end - part.first);
    delay_ = std::max(delay_, part.delay);
  }
  if (copied < total * kMinCopiedShare) {
    error = "there are too few whole groups of pictures to copy";
    return false;
  }
  estimatedBytes_ = static_cast<int64_t>(static_cast<double>(estimatedBytes_) * total / copied);
  if (copiesOnly())
    return true;

  if (!job_.allowEncoding || video.codec_id != AV_CODEC_ID_H264) {
    error = "the cuts are not on keyframes";
    return false;
  }
  if (!x264Profile(video.profile) ||
      (video.format != AV_PIX_FMT_YUV420P && video.format != AV_PIX_FMT_YUVJ420P) ||
      !configuration_.parse({video.extradata, static_cast<size_t>(video.extradata_size)}) ||
      configuration_.sps.size() > 30) {
    error = "this H.264 format cannot be matched";
    return false;
  }
  bool used[256] = {};
  for (const auto* sets : {&configuration_.sps, &configuration_.pps}) {
    for (const auto& unit : *sets) {
      const int id = h264::parameterSetId(unit);
      if (id < 0 || id > 255) {
        error = "damaged H.264 headers";
        return false;
      }
      used[id] = true;
      h264::appendUnit(sourceHeaders_, unit);
    }
  }
  for (parameterSetId_ = 1; parameterSetId_ < 32 && used[parameterSetId_];)
    parameterSetId_++;
  if (parameterSetId_ == 32) {
    error = "no free H.264 parameter set";
    return false;
  }
  return true;
}

// Reads the keyframe whose index entry has this (decoding) time.
bool Splicer::readKey(int64_t entryTime, Key& key)
{
  // Demuxers may compare presentation times, which are a little later.
  if (av_seek_frame(input_.get(), stream_->index, entryTime + 3 * frameDuration_, AVSEEK_FLAG_BACKWARD) < 0)
    return false;
  const ff::PacketPtr packet = ff::makePacket();
  while (av_read_frame(input_.get(), packet.get()) >= 0) {
    if (packet->stream_index == stream_->index) {
      if (packet->pts == AV_NOPTS_VALUE || packet->dts == AV_NOPTS_VALUE || packet->dts != entryTime)
        return false;
      key = {packet->pts, packet->dts, standsAlone(*packet, stream_->codecpar->codec_id)};
      return true;
    }
    av_packet_unref(packet.get());
  }
  return false;
}

bool Splicer::planPiece(const media::TimelinePiece& piece, std::string& error)
{
  ff::FramePtr frame;
  if (!reader_.seek(piece.sourceStart) ||
      reader_.next(frame, [] { return false; }) != media::VideoReader::Result::Frame) {
    error = "the first picture could not be read";
    return false;
  }
  const double unit = av_q2d(stream_->time_base);
  const int64_t first = frame->pts;
  // Like in a full export, the output follows the source's frame grid from the
  // picture on screen at the cut.
  const double offset = std::max(0.0, piece.sourceStart - reader_.seconds(first));
  const auto held = static_cast<int64_t>(std::floor(offset / reader_.frameDuration() + 0.1));
  const int64_t anchor = first + held * frameDuration_;
  const int64_t length = std::llround((piece.timelineEnd - piece.timelineStart) / unit);
  const int64_t limit = anchor + length - frameDuration_ / 2;
  SplicePart base;
  base.start = std::llround(piece.timelineStart / unit);
  base.shift = base.start - anchor;

  const int entries = avformat_index_get_entries_count(stream_);
  if (entries <= 0) {
    error = "the file has no index";
    return false;
  }
  // Whole groups of pictures from `from` to `to`.
  Key from, to;
  bool hasFrom = false, hasTo = false;
  Key last; // newest clean keyframe before the limit
  for (int i = 0; i < entries; i++) {
    const AVIndexEntry* entry = avformat_index_get_entry(stream_, i);
    if (!(entry->flags & AVINDEX_KEYFRAME) || entry->timestamp < first - 20 * frameDuration_)
      continue;
    // Between the first one and the limit only the last one matters.
    if (hasFrom) {
      const int next = [&] {
        for (int n = i + 1; n < entries; n++) {
          if (avformat_index_get_entry(stream_, n)->flags & AVINDEX_KEYFRAME)
            return n;
        }
        return entries;
      }();
      if (next < entries && avformat_index_get_entry(stream_, next)->timestamp < limit - 20 * frameDuration_)
        continue;
    }
    Key key;
    if (!readKey(entry->timestamp, key)) {
      error = "the index does not match the file";
      return false;
    }
    if (!key.clean)
      continue;
    if (!hasFrom) {
      if (key.pts < first || (held > 0 && key.pts == first))
        continue;
      if (key.pts >= limit)
        break;
      from = last = key;
      hasFrom = true;
    } else if (key.pts < limit) {
      last = key;
    } else {
      to = key;
      hasTo = true;
      break;
    }
  }
  SplicePart encoded = base;
  encoded.first = first;
  encoded.end = limit;
  if (!hasFrom) {
    parts_.push_back(encoded);
    return true;
  }
  const int64_t delay = from.pts - from.dts;
  const int64_t newest = avformat_index_get_entry(stream_, entries - 1)->timestamp + delay;
  SplicePart copied = base;
  copied.copy = true;
  copied.first = from.pts;
  copied.start = from.pts + base.shift;
  copied.delay = delay;
  if (newest < limit)
    copied.end = kToTheEnd;
  else if (hasTo && to.pts - frameDuration_ < limit)
    copied.end = to.pts; // the limit lies right before this keyframe
  else
    copied.end = last.pts;

  if (from.pts > first) {
    encoded.end = from.pts;
    parts_.push_back(encoded);
  }
  if (copied.end > copied.first) {
    parts_.push_back(copied);
    for (int i = 0; i < entries; i++) {
      const AVIndexEntry* entry = avformat_index_get_entry(stream_, i);
      if (entry->timestamp + delay >= copied.first && entry->timestamp + delay < copied.end)
        estimatedBytes_ += entry->size;
    }
  }
  if (copied.end < limit) {
    encoded = base;
    encoded.first = copied.end;
    encoded.start = copied.end + base.shift;
    encoded.end = limit;
    parts_.push_back(encoded);
  }
  return true;
}

bool Splicer::openEncoder(VideoEncoder& encoder, std::string& error) const
{
  const AVCodecParameters& video = *stream_->codecpar;
  VideoFormat format;
  format.width = video.width;
  format.height = video.height;
  format.frameRate = reader_.frameRate();
  format.timeBase = stream_->time_base;
  format.range = video.color_range;
  format.space = video.color_space;
  format.primaries = video.color_primaries;
  format.transfer = video.color_trc;
  format.chroma = video.chroma_location;
  const int bitrate = static_cast<int>(std::clamp<int64_t>(video.bit_rate / 1000 * 2, 4000, 200000));
  return encoder.open("libx264", format, AV_PIX_FMT_YUV420P, bitrate, true, {},
                      {{"crf", kEncodedQuality},
                       {"profile", x264Profile(video.profile)},
                       // Without reordering the pictures fit between any others.
                       {"bf", "0"},
                       {"threads", kEncodeThreads},
                       {"x264-params", "sps-id=" + std::to_string(parameterSetId_)}},
                      error);
}

bool Splicer::write(const std::string& path, AudioTrack* audio, const Progress& progress, std::string& error)
{
  AVCodecParameters* raw = avcodec_parameters_alloc();
  const std::unique_ptr<AVCodecParameters, void (*)(AVCodecParameters*)> parameters(
      raw, [](AVCodecParameters* p) { avcodec_parameters_free(&p); });
  if (!raw || avcodec_parameters_copy(raw, stream_->codecpar) < 0) {
    error = "Out of memory";
    return false;
  }
  if (!copiesOnly()) {
    // The file's header lists both kinds of parameter sets. They are repeated
    // at every joint too, for decoders that only look there.
    VideoEncoder encoder;
    if (!openEncoder(encoder, error))
      return false;
    h264::Configuration both = configuration_;
    const AVCodecContext& context = *encoder.context();
    for (const h264::Bytes unit : h264::splitAnnexB({context.extradata, static_cast<size_t>(context.extradata_size)})) {
      const int type = h264::unitType(unit);
      if (type != h264::kSps && type != h264::kPps)
        continue;
      if (h264::parameterSetId(unit) != parameterSetId_) {
        error = "x264 did not use the free parameter set";
        return false;
      }
      (type == h264::kSps ? both.sps : both.pps).emplace_back(unit.begin(), unit.end());
      h264::appendUnit(encodedHeaders_, unit);
      if (type == h264::kSps)
        both.head[3] = std::max(both.head[3], unit[3]); // the higher level of the two
    }
    const std::vector<uint8_t> extradata = both.serialize();
    av_freep(&raw->extradata);
    raw->extradata = static_cast<uint8_t*>(av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    raw->extradata_size = static_cast<int>(extradata.size());
    std::memcpy(raw->extradata, extradata.data(), extradata.size());
  }
  Mp4Output output;
  if (!output.open(path, *raw, stream_->time_base, reader_.frameRate(), audio, input_->metadata, error))
    return false;
  bool stopped = false;
  for (const SplicePart& part : parts_) {
    const bool written = part.copy ? copyPart(part, output, progress, stopped, error)
                                   : encodePart(part, output, progress, stopped, error);
    if (!written || stopped)
      return false;
  }
  return output.finish(error);
}

bool Splicer::writePacket(AVPacket& packet, Mp4Output& output, std::string& error)
{
  // Rounded timestamps can collide at a joint.
  if (lastDts_ != INT64_MIN && packet.dts <= lastDts_)
    packet.dts = lastDts_ + 1;
  if (packet.dts > packet.pts) {
    error = "the timestamps at a cut do not fit together";
    return false;
  }
  lastDts_ = packet.dts;
  packet.duration = frameDuration_;
  return output.writeVideo(packet, error);
}

// A packet with parameter sets in front. Null when out of memory.
static ff::PacketPtr withHeaders(const std::vector<uint8_t>& headers, h264::Bytes data, const AVPacket& like)
{
  ff::PacketPtr packet = ff::makePacket();
  if (!packet || av_new_packet(packet.get(), static_cast<int>(headers.size() + data.size())) < 0)
    return nullptr;
  std::copy(headers.begin(), headers.end(), packet->data);
  std::copy(data.begin(), data.end(), packet->data + headers.size());
  packet->pts = like.pts;
  packet->dts = like.dts;
  packet->flags = like.flags;
  return packet;
}

bool Splicer::copyPart(const SplicePart& part, Mp4Output& output, const Progress& progress, bool& stopped,
                       std::string& error)
{
  const int64_t entryTime = part.first - part.delay;
  if (av_seek_frame(input_.get(), stream_->index, entryTime + 3 * frameDuration_, AVSEEK_FLAG_BACKWARD) < 0) {
    error = "the source could not be read";
    return false;
  }
  ff::PacketPtr packet = ff::makePacket();
  bool begun = false;
  while (av_read_frame(input_.get(), packet.get()) >= 0) {
    if (packet->stream_index != stream_->index) {
      av_packet_unref(packet.get());
      continue;
    }
    if (!begun && packet->pts != part.first) {
      error = "the source could not be read at a keyframe";
      return false;
    }
    if ((packet->flags & AV_PKT_FLAG_KEY) && packet->pts >= part.end)
      break;
    packet->pts += part.shift;
    packet->dts += part.shift + part.delay - delay_;
    av_packet_free_side_data(packet.get());
    if (!begun && !encodedHeaders_.empty()) {
      ff::PacketPtr first =
          withHeaders(sourceHeaders_, {packet->data, static_cast<size_t>(packet->size)}, *packet);
      if (!first) {
        error = "Out of memory";
        return false;
      }
      packet = std::move(first);
    }
    begun = true;
    const double time = seconds(packet->pts);
    if (!writePacket(*packet, output, error))
      return false;
    av_packet_unref(packet.get());
    if (!progress(time)) {
      stopped = true;
      return true;
    }
  }
  if (!begun)
    error = "the source ended early";
  return begun;
}

bool Splicer::encodePart(const SplicePart& part, Mp4Output& output, const Progress& progress, bool& stopped,
                         std::string& error)
{
  VideoEncoder encoder;
  if (!openEncoder(encoder, error))
    return false;
  bool first = true;
  bool failed = false;
  const auto onPacket = [&](AVPacket& packet) {
    std::vector<uint8_t> data;
    for (const h264::Bytes unit : h264::splitAnnexB({packet.data, static_cast<size_t>(packet.size)})) {
      const int type = h264::unitType(unit);
      if (type >= h264::kSlice && type <= h264::kIdrSlice)
        h264::appendUnit(data, unit);
    }
    packet.dts = packet.pts - delay_;
    const ff::PacketPtr converted = withHeaders(first ? encodedHeaders_ : std::vector<uint8_t>(), data, packet);
    first = false;
    if (!converted)
      error = "Out of memory";
    failed = !converted || !writePacket(*converted, output, error);
    return !failed;
  };
  if (!reader_.seek(reader_.seconds(part.first))) {
    error = reader_.error();
    return false;
  }
  bool any = false;
  for (;;) {
    ff::FramePtr frame;
    const media::VideoReader::Result result = reader_.next(frame, [] { return false; });
    if (result == media::VideoReader::Result::Error) {
      error = reader_.error();
      return false;
    }
    if (result == media::VideoReader::Result::End || frame->pts >= part.end)
      break;
    if (frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P) {
      error = "unexpected pixel format";
      return false;
    }
    frame->format = AV_PIX_FMT_YUV420P;
    // The first picture may have begun before the cut.
    frame->pts = std::max(frame->pts + part.shift, part.start);
    frame->pict_type = AV_PICTURE_TYPE_NONE;
    frame->flags &= ~AV_FRAME_FLAG_KEY;
    const double time = seconds(frame->pts);
    if (!encoder.encode(frame.get(), onPacket, error) || failed)
      return false;
    any = true;
    if (!progress(time)) {
      stopped = true;
      return true;
    }
  }
  if (!any) {
    error = "a cut has no pictures";
    return false;
  }
  return encoder.encode(nullptr, onPacket, error) && !failed;
}

bool Splicer::verify(const std::string& path, std::string& error) const
{
  struct Moment {
    double source = 0;
    double output = 0;
  };
  std::vector<Moment> moments;
  for (size_t i = 0; i < parts_.size() && moments.size() < kMaxVerifiedJoints * 2; i++) {
    const SplicePart& part = parts_[i];
    const int64_t later = frameDuration_ / 4; // well inside the picture
    moments.push_back({seconds(part.first - start_ + later), seconds(std::max(part.start, part.first + part.shift) + later)});
    if (i + 1 < parts_.size()) {
      const int64_t end = part.end - frameDuration_ / 2;
      moments.push_back({seconds(end - start_), seconds(end + part.shift)});
    }
  }
  std::vector<std::future<std::string>> checks;
  for (const Moment& moment : moments)
    checks.push_back(std::async(std::launch::async, [this, &path, moment] {
      std::string problem;
      picturesMatch(job_.input, moment.source, path, moment.output, problem);
      return problem;
    }));
  for (auto& check : checks) {
    const std::string problem = check.get();
    if (error.empty())
      error = problem;
  }
  return error.empty();
}

bool picturesMatch(const std::string& source, double sourceSec, const std::string& output, double outputSec,
                   std::string& error)
{
  constexpr int kWidth = 192, kHeight = 108;
  // Re-encoding changes a small picture by a level or two. A wrong, green or
  // torn picture is far beyond this.
  constexpr double kMaxDifference = 10;
  media::Image expected, actual;
  if (!media::extractFrame(source, sourceSec, kWidth, kHeight, expected, error) ||
      !media::extractFrame(output, outputSec, kWidth, kHeight, actual, error))
    return false;
  if (expected.width != actual.width || expected.height != actual.height) {
    // Rounding to even sides can differ by a pixel between the two sizes.
    if (std::abs(expected.width - actual.width) > 2 || std::abs(expected.height - actual.height) > 2) {
      error = "the output has the wrong shape";
      return false;
    }
  }
  const int width = std::min(expected.width, actual.width);
  const int height = std::min(expected.height, actual.height);
  double sum = 0;
  for (int y = 0; y < height; y++) {
    const uint8_t* a = expected.bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(expected.width) * 4;
    const uint8_t* b = actual.bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(actual.width) * 4;
    for (int x = 0; x < width * 4; x++)
      sum += std::abs(a[x] - b[x]);
  }
  const double difference = sum / (static_cast<double>(width) * height * 3);
  if (difference <= kMaxDifference)
    return true;
  char text[96];
  snprintf(text, sizeof text, "the picture at %.3f s is wrong (off by %.0f levels)", outputSec, difference);
  error = text;
  return false;
}

} // namespace shard::exporter
