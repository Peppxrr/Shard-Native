#include "render.h"

#include "bounded_queue.h"
#include "gpu_frames.h"
#include "pixels.h"
#include "video_reader.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace shard::exporter {

namespace {

// Decoder pictures NVENC and AMF keep while they encode, plus our own queues.
constexpr int kGpuHeldFrames = 28;
constexpr int kHardwareHeldFrames = 8;
constexpr size_t kQueueLength = 4;
constexpr int kScaleThreads = 4;
// How much of a frame a picture may come after its slot and still fill it.
constexpr double kTickSlack = 0.5;

// One slot of the output's frame grid. No picture: black.
struct Tick {
  int64_t number = 0;
  std::shared_ptr<AVFrame> picture;
};

class Render {
public:
  Render(const RenderJob& job, const RenderEvents& events)
      : job_(job), events_(events), decoded_(kQueueLength), converted_(kQueueLength)
  {
  }

  RenderResult run(std::string& error)
  {
    media::VideoReaderOptions options;
    if (job_.path != RenderPath::Software) {
      options.device = job_.device;
      options.heldFrames = job_.path == RenderPath::Gpu ? kGpuHeldFrames : kHardwareHeldFrames;
      if (!options.device) {
        error = "no GPU decoder";
        return RenderResult::Failed;
      }
    }
    const bool video =
        std::any_of(job_.pieces.begin(), job_.pieces.end(), [](const media::TimelinePiece& p) { return !p.gap; });
    if (video && !reader_.open(job_.input, options, error))
      return RenderResult::Failed;
    if (video && job_.path != RenderPath::Software && !reader_.hardware()) {
      error = "the GPU cannot decode this video";
      return RenderResult::Failed;
    }
    if (job_.path == RenderPath::Gpu) {
      gpu_ = GpuFrames::create(job_.device, job_.encoder, job_.size, error);
      if (!gpu_)
        return RenderResult::Failed;
    }

    std::thread decoding([this] {
      decode();
      decoded_.end();
    });
    std::thread converting([this] {
      convert();
      converted_.end();
    });
    const RenderResult result = encode(error);
    decoded_.abort();
    converted_.abort();
    decoding.join();
    converting.join();
    // What went wrong in the other threads ended this one early.
    std::lock_guard lock(mutex_);
    if (result != RenderResult::EncoderFailed && !error_.empty()) {
      error = error_;
      return RenderResult::Failed;
    }
    return result;
  }

private:
  void fail(const std::string& reason)
  {
    {
      std::lock_guard lock(mutex_);
      if (error_.empty())
        error_ = reason;
    }
    decoded_.abort();
    converted_.abort();
  }

  // ---- first thread: the right source picture for every slot

  void decode()
  {
    const double rate = av_q2d(job_.frameRate);
    int64_t number = 0;
    for (const media::TimelinePiece& piece : job_.pieces) {
      const int64_t end = &piece == &job_.pieces.back()
                              ? job_.frames
                              : std::min<int64_t>(job_.frames, std::llround(piece.timelineEnd * rate));
      if (piece.gap) {
        for (; number < end; number++) {
          if (!decoded_.push({number, nullptr}))
            return;
        }
      } else if (number < end && !decodePiece(piece, number, end)) {
        return;
      }
    }
  }

  bool decodePiece(const media::TimelinePiece& piece, int64_t& number, int64_t end)
  {
    const auto cancelled = [this] { return events_.cancelled(); };
    ff::FramePtr frame;
    if (!reader_.seek(piece.sourceStart) ||
        reader_.next(frame, cancelled) != media::VideoReader::Result::Frame) {
      if (!cancelled())
        fail("Could not read the source at " + std::to_string(piece.sourceStart) + " s: " + reader_.error());
      return false;
    }
    if (job_.path == RenderPath::Gpu && !reader_.hardware()) {
      fail("the GPU cannot decode this video");
      return false;
    }
    std::shared_ptr<AVFrame> current(frame.release(), ff::FrameDeleter{});
    const double rate = av_q2d(job_.frameRate);
    // The slots follow the source's own frames, whatever fraction of a frame
    // the cut lies off: each source frame then fills exactly one slot.
    const double first = reader_.seconds(*current);
    const double anchor = first + std::floor(std::max(0.0, piece.sourceStart - first) * rate + 0.1) / rate;
    std::shared_ptr<AVFrame> next;
    bool ended = false;
    for (int64_t slot = 0; number < end; number++, slot++) {
      const double time = anchor + (static_cast<double>(slot) + kTickSlack) / rate;
      for (;;) {
        if (!next && !ended) {
          const media::VideoReader::Result result = reader_.next(frame, cancelled);
          if (result == media::VideoReader::Result::Frame) {
            next.reset(frame.release(), ff::FrameDeleter{});
          } else if (result == media::VideoReader::Result::End) {
            ended = true;
          } else {
            if (!cancelled())
              fail(reader_.error());
            return false;
          }
        }
        if (!next || reader_.seconds(*next) > time)
          break;
        current = std::move(next);
        next.reset();
      }
      if (!decoded_.push({number, current}))
        return false;
    }
    return true;
  }

  // ---- second thread: size and pixel format the encoder wants

  void convert()
  {
    std::shared_ptr<AVFrame> lastSource, lastResult, black;
    while (std::optional<Tick> tick = decoded_.pop()) {
      if (!tick->picture) {
        if (!black)
          black = makeBlack();
        if (!black)
          return;
        tick->picture = black;
      } else {
        // Held pictures are converted once.
        if (tick->picture != lastSource) {
          lastResult = convertPicture(tick->picture);
          lastSource = tick->picture;
          if (!lastResult)
            return;
        }
        tick->picture = lastResult;
      }
      if (!converted_.push(std::move(*tick)))
        return;
    }
  }

  std::shared_ptr<AVFrame> share(ff::FramePtr frame) { return {frame.release(), ff::FrameDeleter{}}; }

  std::shared_ptr<AVFrame> convertPicture(const std::shared_ptr<AVFrame>& picture)
  {
    std::string error;
    if (gpu_) {
      if (!picture->hw_frames_ctx) {
        fail("the GPU stopped decoding");
        return nullptr;
      }
      const auto* pool = reinterpret_cast<const AVHWFramesContext*>(picture->hw_frames_ctx->data);
      if (pool->sw_format != AV_PIX_FMT_NV12) {
        fail("not an 8 bit video");
        return nullptr;
      }
      if (gpu_->takesDecoderFrames() && Size{picture->width, picture->height} == job_.size)
        return picture;
      ff::FramePtr scaled = gpu_->scale(*picture, error);
      if (!scaled)
        fail(error);
      return share(std::move(scaled));
    }
    ff::FramePtr frame = media::toSystemMemory(*picture, error);
    if (frame) {
      const auto given = static_cast<AVPixelFormat>(frame->format);
      if (pixels_ == AV_PIX_FMT_NONE) {
        // x264 takes the decoder's layout as it is.
        const bool keeps = job_.encoder == "libx264" && (given == AV_PIX_FMT_NV12 || given == AV_PIX_FMT_YUV420P);
        pixels_ = keeps ? given : softwarePixels();
      }
      if (given != pixels_ || Size{frame->width, frame->height} != job_.size)
        frame = media::convertFrame(scaler_, *frame, pixels_, job_.size.width, job_.size.height, error, SWS_BICUBIC,
                                    kScaleThreads);
    }
    if (!frame)
      fail(error);
    return share(std::move(frame));
  }

  AVPixelFormat softwarePixels() const
  {
    const ExportEncoderInfo* encoder = findEncoder(job_.encoder);
    return encoder && encoder->hardware ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P;
  }

  std::shared_ptr<AVFrame> makeBlack()
  {
    std::string error;
    if (gpu_) {
      ff::FramePtr frame = gpu_->black(error);
      if (!frame)
        fail(error);
      return share(std::move(frame));
    }
    if (pixels_ == AV_PIX_FMT_NONE)
      pixels_ = softwarePixels();
    ff::FramePtr frame = ff::makeFrame();
    frame->format = pixels_;
    frame->width = job_.size.width;
    frame->height = job_.size.height;
    if (av_frame_get_buffer(frame.get(), 0) < 0) {
      fail("Out of memory");
      return nullptr;
    }
    const ptrdiff_t strides[4] = {frame->linesize[0], frame->linesize[1], frame->linesize[2], 0};
    av_image_fill_black(frame->data, strides, pixels_, AVCOL_RANGE_MPEG, frame->width, frame->height);
    return share(std::move(frame));
  }

  // ---- this thread: encode and write

  VideoFormat sourceFormat() const
  {
    VideoFormat format;
    format.width = job_.size.width;
    format.height = job_.size.height;
    format.frameRate = job_.frameRate;
    format.timeBase = av_inv_q(job_.frameRate);
    if (const AVStream* stream = reader_.stream()) {
      const AVCodecParameters& source = *stream->codecpar;
      format.range = source.color_range;
      format.space = source.color_space;
      format.primaries = source.color_primaries;
      format.transfer = source.color_trc;
      format.chroma = source.chroma_location;
      // Untagged HD video is BT.709. Say so, or players take a smaller export
      // for BT.601 and shift its colours.
      if (format.space == AVCOL_SPC_UNSPECIFIED && source.height >= 720) {
        format.space = AVCOL_SPC_BT709;
        if (format.primaries == AVCOL_PRI_UNSPECIFIED)
          format.primaries = AVCOL_PRI_BT709;
        if (format.transfer == AVCOL_TRC_UNSPECIFIED)
          format.transfer = AVCOL_TRC_BT709;
      }
    }
    return format;
  }

  RenderResult encode(std::string& error)
  {
    VideoEncoder encoder;
    bool stopped = false;
    const auto onPacket = [&](AVPacket& packet) {
      std::string problem;
      if (packet.duration <= 0)
        packet.duration = 1;
      if (events_.packet(packet, problem))
        return true;
      stopped = true;
      if (!problem.empty())
        fail(problem);
      return false;
    };
    while (std::optional<Tick> tick = converted_.pop()) {
      if (events_.cancelled())
        return RenderResult::Stopped;
      if (!encoder.context()) {
        const AVPixelFormat pixels = gpu_ ? gpu_->format() : static_cast<AVPixelFormat>(tick->picture->format);
        const ff::BufferRef pool = gpu_ ? gpu_->pool() : ff::BufferRef();
        if (!encoder.open(job_.encoder, sourceFormat(), pixels, job_.bitrateKbps, job_.quality, pool, {}, error))
          return RenderResult::EncoderFailed;
        if (!events_.opened(*encoder.context(), error)) {
          fail(error);
          return RenderResult::Failed;
        }
      }
      // A reference with its own time: held pictures are sent several times.
      const ff::FramePtr frame(av_frame_clone(tick->picture.get()));
      if (!frame) {
        error = "Out of memory";
        return RenderResult::Failed;
      }
      frame->pts = tick->number;
      frame->duration = 1;
      frame->time_base = av_inv_q(job_.frameRate);
      frame->pict_type = AV_PICTURE_TYPE_NONE;
      frame->flags &= ~AV_FRAME_FLAG_KEY;
      if (!encoder.encode(frame.get(), onPacket, error))
        return RenderResult::EncoderFailed;
      if (stopped)
        return RenderResult::Stopped;
    }
    {
      std::lock_guard lock(mutex_);
      if (!error_.empty())
        return RenderResult::Failed;
    }
    if (events_.cancelled())
      return RenderResult::Stopped;
    if (!encoder.context()) {
      error = "The video has no pictures";
      return RenderResult::Failed;
    }
    if (!encoder.encode(nullptr, onPacket, error))
      return RenderResult::EncoderFailed;
    return stopped ? RenderResult::Stopped : RenderResult::Done;
  }

  const RenderJob& job_;
  const RenderEvents& events_;
  media::VideoReader reader_;
  std::unique_ptr<GpuFrames> gpu_;
  ff::SwsPtr scaler_;
  AVPixelFormat pixels_ = AV_PIX_FMT_NONE;
  BoundedQueue<Tick> decoded_;
  BoundedQueue<Tick> converted_;
  std::mutex mutex_;
  std::string error_;
};

} // namespace

const char* pathName(RenderPath path)
{
  switch (path) {
  case RenderPath::Gpu: return "gpu";
  case RenderPath::HardwareDecode: return "hwdecode";
  case RenderPath::Software: break;
  }
  return "software";
}

RenderResult renderVideo(const RenderJob& job, const RenderEvents& events, std::string& error)
{
  return Render(job, events).run(error);
}

} // namespace shard::exporter
