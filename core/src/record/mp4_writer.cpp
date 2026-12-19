// Stream setup, colour tags and the tolerance for single bad packets follow
// plugins/obs-ffmpeg/ffmpeg-mux/ffmpeg-mux.c of OBS Studio 32.2.1
// (https://github.com/obsproject/obs-studio), the helper process this class
// replaces. That file is under the ISC license, which is compatible with the
// GPL-2.0 of this project:
//
//   Copyright (c) 2023 Lain Bailey <lain@obsproject.com>
//
//   Permission to use, copy, modify, and distribute this software for any
//   purpose with or without fee is hereby granted, provided that the above
//   copyright notice and this permission notice appear in all copies.
//
//   THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
//   WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
//   MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
//   ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
//   WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
//   ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
//   OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
#include "record/mp4_writer.h"

#include "log.h"
#include "record/media_file.h"
#include "replay/bitstream.h"

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4244) // FFmpeg's inline helpers narrow on purpose
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/log.h>
#include <libavutil/mathematics.h>
#include <libavutil/mem.h>
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <vector>

namespace shard {

namespace {

// A clip is written in one burst, so large blocks; a recording writes one
// fragment at a time and is flushed after each.
constexpr int kClipBufferBytes = 1 << 20;
constexpr int kRecordingBufferBytes = 1 << 18;
// Keyframes cut a fragment every two seconds. This bounds what a crash can
// lose when an encoder's keyframes are further apart or video stalls.
constexpr const char* kMaxFragmentUs = "4000000";
// Audio that may wait for the first video packet before the oldest is dropped.
constexpr size_t kMaxHeldPackets = 4096;

std::string ffmpegError(int code)
{
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof(text));
  return text;
}

// libavformat logs to stderr itself unless told otherwise; the core's stderr
// is written only by the asynchronous log.
void routeFfmpegLog()
{
  static std::once_flag once;
  std::call_once(once, [] {
    av_log_set_callback([](void* context, int level, const char* format, va_list args) {
      if (level > AV_LOG_WARNING)
        return;
      char line[1024];
      int prefix = 1;
      av_log_format_line2(context, level, format, args, line, sizeof(line), &prefix);
      size_t length = std::strlen(line);
      while (length && (line[length - 1] == '\n' || line[length - 1] == '\r'))
        line[--length] = 0;
      if (length)
        logFormat("[ffmpeg][%s] %s", level <= AV_LOG_ERROR ? "error" : "warn", line);
    });
  });
}

class Mp4WriterImpl final : public Mp4Writer {
public:
  Mp4WriterImpl() { routeFfmpegLog(); }
  ~Mp4WriterImpl() override { release(); }

  bool open(const std::string& path, const MediaFormat& format, Mode mode, int64_t originUs,
            std::string& error) override
  {
    if (file_ || failed_)
      return fail("the writer was already used", error);
    const VideoStreamInfo& video = format.video;
    if (video.codec != "h264" && video.codec != "hevc" && video.codec != "av1")
      return fail("unsupported video codec '" + video.codec + "'", error);
    if (video.width <= 0 || video.height <= 0 || video.fps <= 0)
      return fail("incomplete video format", error);
    for (const auto& audio : format.audio)
      if (audio.codec != "aac" || audio.sampleRate <= 0 || audio.channels <= 0)
        return fail("unsupported audio format '" + audio.codec + "'", error);
    format_ = format;
    mode_ = mode;
    originUs_ = originUs;
    std::string reason;
    file_ = createMediaFile(path, reason);
    if (!file_)
      return fail(reason, error);
    return true;
  }

  bool write(const EncodedPacket& packet, std::string& error) override
  {
    if (failed_ || !file_)
      return fail("the writer is not open", error);
    // The header needs the parameter sets and whether the stream uses start
    // codes, which the first keyframe answers for every encoder.
    if (!context_) {
      if (packet.kind == EncodedPacket::Kind::Audio) {
        if (held_.size() >= kMaxHeldPackets)
          held_.erase(held_.begin(), held_.begin() + kMaxHeldPackets / 2);
        held_.push_back(packet);
        return true;
      }
      if (!writeHeader(packet, error))
        return false;
      for (const auto& held : held_)
        if (!writePacket(held, error))
          return false;
      held_.clear();
      held_.shrink_to_fit();
    }
    return writePacket(packet, error);
  }

  bool finish(std::string& error) override
  {
    if (failed_ || !file_)
      return fail("the writer is not open", error);
    if (!context_)
      return fail("no video was written", error);
    const int result = av_write_trailer(context_);
    avio_flush(io_);
    if (result < 0 || io_->error < 0)
      return failIo(result < 0 ? result : io_->error, error);
    const bool closed = file_->close();
    file_.reset();
    release();
    return closed || fail("could not write the file", error);
  }

private:
  struct Stream {
    AVStream* stream = nullptr;
    int64_t lastDts = AV_NOPTS_VALUE;
  };

  bool fail(const std::string& message, std::string& error)
  {
    if (failure_.empty())
      failure_ = message;
    failed_ = true;
    error = failure_;
    return false;
  }

  bool failIo(int code, std::string& error)
  {
    return fail(ioFailed_ ? "could not write to the disk (" + ffmpegError(code) + ")" : ffmpegError(code), error);
  }

  void release()
  {
    avformat_free_context(context_);
    context_ = nullptr;
    if (io_) {
      av_freep(&io_->buffer);
      avio_context_free(&io_);
    }
    av_packet_free(&packet_);
    held_.clear();
    if (file_)
      file_->close();
    file_.reset();
  }

  // Extradata in the layout the muxer expects for this packet layout: it
  // converts Annex B parameter sets to avcC/hvcC and start codes to lengths by
  // itself, but only when both use start codes.
  std::optional<std::vector<uint8_t>> codecHeader(const EncodedPacket& first) const
  {
    const std::string& codec = format_.video.codec;
    const uint8_t* data = first.buffer.data.get();
    std::vector<uint8_t> header = format_.video.extradata;
    if (header.empty())
      header = bitstream::parameterSets(codec, data, first.buffer.size);
    else if (codec != "av1" && header[0] == 1 && bitstream::isAnnexB(data, first.buffer.size))
      header = bitstream::annexBFromRecord(codec, header);
    if (header.empty())
      return std::nullopt;
    if (codec != "av1" && header[0] != 1 && !bitstream::isAnnexB(data, first.buffer.size))
      return std::nullopt;
    return header;
  }

  static bool setExtradata(AVCodecParameters* parameters, const std::vector<uint8_t>& data)
  {
    if (data.empty())
      return true;
    parameters->extradata = static_cast<uint8_t*>(av_mallocz(data.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!parameters->extradata)
      return false;
    std::memcpy(parameters->extradata, data.data(), data.size());
    parameters->extradata_size = static_cast<int>(data.size());
    return true;
  }

  bool addVideoStream(const std::vector<uint8_t>& header)
  {
    const VideoStreamInfo& info = format_.video;
    AVStream* stream = avformat_new_stream(context_, nullptr);
    if (!stream)
      return false;
    stream->id = static_cast<int>(context_->nb_streams) - 1;
    stream->time_base = {1, info.fps};
    stream->avg_frame_rate = {info.fps, 1};
    AVCodecParameters* parameters = stream->codecpar;
    parameters->codec_type = AVMEDIA_TYPE_VIDEO;
    parameters->codec_id = info.codec == "h264" ? AV_CODEC_ID_H264
        : info.codec == "hevc"                  ? AV_CODEC_ID_HEVC
                                                : AV_CODEC_ID_AV1;
    // Apple's players open HEVC only as hvc1 (parameter sets in the header).
    if (info.codec == "hevc")
      parameters->codec_tag = MKTAG('h', 'v', 'c', '1');
    parameters->bit_rate = static_cast<int64_t>(info.bitrateKbps) * 1000;
    parameters->width = info.width;
    parameters->height = info.height;
    // The capture pipeline always delivers Rec.709 limited range NV12.
    parameters->color_primaries = AVCOL_PRI_BT709;
    parameters->color_trc = AVCOL_TRC_BT709;
    parameters->color_space = AVCOL_SPC_BT709;
    parameters->color_range = AVCOL_RANGE_MPEG;
    parameters->chroma_location = AVCHROMA_LOC_LEFT;
    streams_.push_back({stream});
    return setExtradata(parameters, header);
  }

  bool addAudioStream(const AudioStreamInfo& info)
  {
    AVStream* stream = avformat_new_stream(context_, nullptr);
    if (!stream)
      return false;
    stream->id = static_cast<int>(context_->nb_streams) - 1;
    stream->time_base = {1, info.sampleRate};
    // The editor names tracks by this title.
    if (!info.title.empty())
      av_dict_set(&stream->metadata, "title", info.title.c_str(), 0);
    AVCodecParameters* parameters = stream->codecpar;
    parameters->codec_type = AVMEDIA_TYPE_AUDIO;
    parameters->codec_id = AV_CODEC_ID_AAC;
    parameters->sample_rate = info.sampleRate;
    parameters->frame_size = info.frameSize;
    // Packet timestamps already account for the encoder's priming samples, so
    // initial_padding stays zero.
    av_channel_layout_default(&parameters->ch_layout, info.channels);
    streams_.push_back({stream});
    return setExtradata(parameters, info.extradata);
  }

  bool writeHeader(const EncodedPacket& first, std::string& error)
  {
    if (!bitstream::isEntryPoint(format_.video.codec, first))
      return fail("the first video packet is not a keyframe", error);
    const auto header = codecHeader(first);
    if (!header)
      return fail("no usable codec parameters for " + format_.video.codec, error);

    int result = avformat_alloc_output_context2(&context_, nullptr, "mp4", nullptr);
    if (result < 0)
      return fail(ffmpegError(result), error);
    const bool clip = mode_ == Mode::Clip;
    const int bufferBytes = clip ? kClipBufferBytes : kRecordingBufferBytes;
    auto* buffer = static_cast<uint8_t*>(av_malloc(bufferBytes));
    if (buffer)
      io_ = avio_alloc_context(buffer, bufferBytes, 1, this, nullptr, &Mp4WriterImpl::ioWrite, &Mp4WriterImpl::ioSeek);
    if (!io_) {
      av_free(buffer);
      return fail("out of memory", error);
    }
    context_->pb = io_;
    context_->flags |= AVFMT_FLAG_CUSTOM_IO;
    packet_ = av_packet_alloc();
    bool ok = packet_ && addVideoStream(*header);
    for (size_t i = 0; ok && i < format_.audio.size(); ++i)
      ok = addAudioStream(format_.audio[i]);
    if (!ok)
      return fail("out of memory", error);

    AVDictionary* options = nullptr;
    if (clip) {
      // Negative timestamps are decode-only preroll: keep them and let the
      // edit list start the presentation at zero. Fragmenting would disable
      // that, which is why clips are regular files. The index stays at the
      // end; moving it to the front means copying the whole clip once more,
      // and nobody streams a local file.
      context_->avoid_negative_ts = AVFMT_AVOID_NEG_TS_DISABLED;
      context_->flush_packets = 0;
      av_dict_set(&options, "use_editlist", "1", 0);
    } else {
      // The header is written before any packet, so there is no edit list to
      // rely on: all tracks shift together until nothing is negative. Without
      // frag_discont the muxer would move each track's first packet to zero
      // and lose the offset between audio and video.
      context_->avoid_negative_ts = AVFMT_AVOID_NEG_TS_MAKE_NON_NEGATIVE;
      av_dict_set(&options, "movflags", "frag_keyframe+empty_moov+frag_discont", 0);
      av_dict_set(&options, "frag_duration", kMaxFragmentUs, 0);
      av_dict_set(&options, "use_editlist", "0", 0);
    }
    result = avformat_write_header(context_, &options);
    av_dict_free(&options);
    if (result < 0 || io_->error < 0)
      return failIo(result < 0 ? result : io_->error, error);
    return true;
  }

  bool writePacket(const EncodedPacket& in, std::string& error)
  {
    const bool video = in.kind == EncodedPacket::Kind::Video;
    const size_t index = video ? 0 : 1 + static_cast<size_t>(in.track);
    if (index >= streams_.size() || in.timebaseDen <= 0 || !in.buffer.size || in.buffer.size > INT_MAX)
      return true;
    Stream& out = streams_[index];
    const AVRational tick{1, in.timebaseDen};
    if (video && videoGap_) {
      if (!bitstream::isEntryPoint(format_.video.codec, in))
        return true;
      videoGap_ = false;
    }
    const int64_t origin = av_rescale(originUs_, in.timebaseDen, 1000000);
    const int64_t dts = av_rescale_q(in.dts - origin, tick, out.stream->time_base);
    // Neither bad timestamps nor a packet the muxer rejects abandon the file;
    // the old helper behaved the same.
    if (out.lastDts != AV_NOPTS_VALUE && dts <= out.lastDts) {
      if (!rejected_++)
        logFormat("[mux][warn] skipped a packet that steps back stream=%zu dts=%lld", index,
                  static_cast<long long>(in.dts));
      return true;
    }
    const int64_t pts = std::max(dts, av_rescale_q(in.pts - origin, tick, out.stream->time_base));
    // MP4 stores pts - dts in 32 bits. A frame shown a day after it is decoded
    // is a broken timestamp, and the muxer would abandon the whole file on it.
    if (pts - dts > INT32_MAX) {
      if (!loggedBadTimestamps_) {
        loggedBadTimestamps_ = true;
        logFormat("[mux][warn] skipped a packet with unusable timestamps stream=%zu pts=%lld dts=%lld origin=%lld "
                  "timebase=1/%d",
                  index, static_cast<long long>(in.pts), static_cast<long long>(in.dts),
                  static_cast<long long>(origin), in.timebaseDen);
      }
      videoGap_ = videoGap_ || video; // what follows refers to the missing frame
      return true;
    }
    out.lastDts = dts;

    // The muxer may keep packets for interleaving; share the payload with it.
    auto* owner = new PacketBuffer(in.buffer);
    packet_->buf = av_buffer_create(const_cast<uint8_t*>(in.buffer.data.get()), in.buffer.size,
                                    [](void* opaque, uint8_t*) { delete static_cast<PacketBuffer*>(opaque); }, owner,
                                    AV_BUFFER_FLAG_READONLY);
    if (!packet_->buf) {
      delete owner;
      return fail("out of memory", error);
    }
    packet_->data = packet_->buf->data;
    packet_->size = static_cast<int>(in.buffer.size);
    packet_->stream_index = static_cast<int>(index);
    packet_->pts = pts;
    packet_->dts = dts;
    const int64_t fallback = video ? 1 : format_.audio[index - 1].frameSize;
    packet_->duration = av_rescale_q(in.duration > 0 ? in.duration : fallback, tick, out.stream->time_base);
    if (!video || bitstream::isEntryPoint(format_.video.codec, in))
      packet_->flags |= AV_PKT_FLAG_KEY;
    // Clips arrive in dts order across streams already; writing them directly
    // also ties any muxer error to this packet. Recordings get audio ahead of
    // the encoder's video and need the muxer's interleaving.
    const int result = mode_ == Mode::Clip ? av_write_frame(context_, packet_)
                                           : av_interleaved_write_frame(context_, packet_);
    av_packet_unref(packet_);
    if (io_->error < 0)
      return failIo(io_->error, error);
    if (result == AVERROR(EINVAL) || result == AVERROR_INVALIDDATA) {
      if (!rejected_++)
        logFormat("[mux][warn] the muxer rejected a packet stream=%zu: %s", index, ffmpegError(result).c_str());
      return true;
    }
    if (result < 0)
      logFormat("[mux][error] stream=%zu pts=%lld dts=%lld origin=%lld timebase=1/%d: %s", index,
                static_cast<long long>(in.pts), static_cast<long long>(in.dts), static_cast<long long>(origin),
                in.timebaseDen, ffmpegError(result).c_str());
    return result >= 0 || failIo(result, error);
  }

  static int ioWrite(void* opaque, const uint8_t* data, int size)
  {
    auto* self = static_cast<Mp4WriterImpl*>(opaque);
    if (!self->ioFailed_ && self->file_ && self->file_->write(data, static_cast<size_t>(size))) {
      self->position_ += size;
      return size;
    }
    self->ioFailed_ = true;
    return AVERROR(EIO);
  }

  static int64_t ioSeek(void* opaque, int64_t offset, int whence)
  {
    auto* self = static_cast<Mp4WriterImpl*>(opaque);
    if (whence == SEEK_CUR)
      offset += self->position_;
    else if (whence != SEEK_SET)
      return AVERROR(ENOSYS);
    if (self->ioFailed_ || !self->file_ || !self->file_->seek(static_cast<uint64_t>(offset))) {
      self->ioFailed_ = true;
      return AVERROR(EIO);
    }
    self->position_ = offset;
    return offset;
  }

  MediaFormat format_;
  Mode mode_ = Mode::Clip;
  int64_t originUs_ = 0;
  std::unique_ptr<MediaFile> file_;
  int64_t position_ = 0;
  bool ioFailed_ = false;
  bool failed_ = false;
  std::string failure_;
  uint64_t rejected_ = 0;
  bool loggedBadTimestamps_ = false;
  bool videoGap_ = false; // until the next keyframe

  AVFormatContext* context_ = nullptr;
  AVIOContext* io_ = nullptr;
  AVPacket* packet_ = nullptr;
  std::vector<Stream> streams_; // video, then audio in track order
  std::vector<EncodedPacket> held_;
};

} // namespace

std::unique_ptr<Mp4Writer> Mp4Writer::create()
{
  return std::make_unique<Mp4WriterImpl>();
}

} // namespace shard
