// RAII over libav*, internal to shard_media and shard-export.
#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace shard::media::ff {

// Routes av_log into the media log once per process. Called by every entry
// point, so FFmpeg never prints to the host's stderr.
void init();

std::string errorText(int code);
void log(const std::string& line);

struct FrameDeleter {
  void operator()(AVFrame* frame) const { av_frame_free(&frame); }
};
struct PacketDeleter {
  void operator()(AVPacket* packet) const { av_packet_free(&packet); }
};
struct CodecDeleter {
  void operator()(AVCodecContext* context) const { avcodec_free_context(&context); }
};
struct InputDeleter {
  void operator()(AVFormatContext* context) const { avformat_close_input(&context); }
};
struct SwsDeleter {
  void operator()(SwsContext* context) const { sws_free_context(&context); }
};
struct SwrDeleter {
  void operator()(SwrContext* context) const { swr_free(&context); }
};
struct GraphDeleter {
  void operator()(AVFilterGraph* graph) const { avfilter_graph_free(&graph); }
};

using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;
using PacketPtr = std::unique_ptr<AVPacket, PacketDeleter>;
using CodecPtr = std::unique_ptr<AVCodecContext, CodecDeleter>;
using InputPtr = std::unique_ptr<AVFormatContext, InputDeleter>;
using SwsPtr = std::unique_ptr<SwsContext, SwsDeleter>;
using SwrPtr = std::unique_ptr<SwrContext, SwrDeleter>;
using GraphPtr = std::unique_ptr<AVFilterGraph, GraphDeleter>;

inline FramePtr makeFrame() { return FramePtr(av_frame_alloc()); }
inline PacketPtr makePacket() { return PacketPtr(av_packet_alloc()); }

// Owning AVBufferRef (hardware devices and frame pools).
class BufferRef {
public:
  BufferRef() = default;
  explicit BufferRef(AVBufferRef* owned) : ref_(owned) {}
  BufferRef(const BufferRef& other) : ref_(other.ref_ ? av_buffer_ref(other.ref_) : nullptr) {}
  BufferRef(BufferRef&& other) noexcept : ref_(std::exchange(other.ref_, nullptr)) {}
  BufferRef& operator=(BufferRef other) noexcept
  {
    std::swap(ref_, other.ref_);
    return *this;
  }
  ~BufferRef() { av_buffer_unref(&ref_); }
  AVBufferRef* get() const { return ref_; }
  AVBufferRef* newRef() const { return ref_ ? av_buffer_ref(ref_) : nullptr; }
  explicit operator bool() const { return ref_ != nullptr; }

private:
  AVBufferRef* ref_ = nullptr;
};

// Opens a file (UTF-8 path) and reads its stream info. nullptr with `error`.
InputPtr openInput(const std::string& path, std::string& error, bool audioOnly = false);

// The video stream shown to the user: the first that is not cover art. -1: none.
int videoStreamIndex(const AVFormatContext* input);

// Seconds are always counted from the file's start time, like ffmpeg and the
// <video> element do.
inline int64_t startOffset(const AVFormatContext* input, const AVStream* stream)
{
  return input->start_time == AV_NOPTS_VALUE
             ? 0
             : av_rescale_q(input->start_time, AVRational{1, AV_TIME_BASE}, stream->time_base);
}

double durationSeconds(const AVFormatContext* input);

// The stream's nominal frame rate. Recordings with dropped frames keep their
// grid rate here, unlike the average rate.
AVRational frameRate(const AVFormatContext* input, const AVStream* stream);

} // namespace shard::media::ff
