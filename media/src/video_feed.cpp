#include "video_feed.h"

#include "hw_device.h"
#include "pixels.h"

#include <algorithm>
#include <cmath>

namespace shard::media {

namespace {

// On top of the player's queue: the picture on screen, the one being added and
// what the renderer still draws.
constexpr int kExtraPictures = 4;
// Pictures decoded after a cut before it is due.
constexpr size_t kPreparedPictures = 3;
// Keeping a second decoder costs a full set of GPU surfaces. It is only worth
// it while cuts follow each other closely.
constexpr double kKeepReaderSec = 10;
// The cut must not show a picture from after the segment's end.
constexpr double kEndSlackSec = 0.002;

FrameMatrix matrixOf(const AVFrame& frame)
{
  switch (effectiveColorSpace(frame)) {
  case AVCOL_SPC_BT470BG:
  case AVCOL_SPC_SMPTE170M:
  case AVCOL_SPC_FCC: return FrameMatrix::Bt601;
  case AVCOL_SPC_BT2020_NCL:
  case AVCOL_SPC_BT2020_CL: return FrameMatrix::Bt2020;
  default: return FrameMatrix::Bt709;
  }
}

FrameTransfer transferOf(const AVFrame& frame)
{
  if (frame.color_trc == AVCOL_TRC_SMPTE2084)
    return FrameTransfer::Pq;
  if (frame.color_trc == AVCOL_TRC_ARIB_STD_B67)
    return FrameTransfer::Hlg;
  return FrameTransfer::Sdr;
}

} // namespace

std::unique_ptr<VideoReader> VideoFeed::newReader(std::string& error)
{
  VideoReaderOptions options;
  options.device = device_;
  options.sampled = true;
  options.heldFrames = static_cast<int>(picturesAhead() + picturesBehind()) + kExtraPictures;
  auto reader = std::make_unique<VideoReader>();
  return reader->open(path_, options, error) ? std::move(reader) : nullptr;
}

bool VideoFeed::open(const std::string& path, MediaInfo& info, std::string& error)
{
  close();
  path_ = path;
  if (!probe(path, info, error))
    return false;
  hasVideo_ = info.video.has_value();
  if (hasVideo_) {
    width_ = info.video->width;
    height_ = info.video->height;
    reader_ = newReader(error);
    if (!reader_)
      return false;
    frameDuration_ = reader_->frameDuration();
  }
  open_ = true;
  return true;
}

void VideoFeed::close()
{
  open_ = false;
  reader_.reset();
  nextReader_.reset();
  preparedFrames_.clear();
  readyFrames_.clear();
  skipped_.reset();
  converter_.reset();
  preparing_ = positioned_ = false;
  ended_ = true;
  retiredFrames_ = 0;
  pieces_.clear();
  length_ = 0;
}

uint64_t VideoFeed::framesDecoded() const
{
  return retiredFrames_ + (reader_ ? reader_->framesDecoded() : 0) + (nextReader_ ? nextReader_->framesDecoded() : 0);
}

void VideoFeed::setTrack(std::vector<TimelinePiece> pieces, double length)
{
  pieces_ = std::move(pieces);
  length_ = length;
  preparing_ = refusedSet_ = false;
  preparedFrames_.clear();
}

bool VideoFeed::seek(double time, double base, double lead)
{
  readyFrames_.clear();
  skipped_.reset();
  positioned_ = false;
  emptyPieces_ = 0;
  ended_ = pieces_.empty();
  if (ended_)
    return true;
  double at = std::max(0.0, time - base);
  // Passes completed since `base` (while looping).
  if (length_ > 0 && at >= length_ + 1e-6) {
    const double passes = std::floor(at / length_);
    base += passes * length_;
    at -= passes * length_;
  }
  size_t index = 0;
  while (index + 1 < pieces_.size() && at >= pieces_[index].timelineEnd - 1e-6)
    index++;
  if (pieces_[index].gap && index > 0 && at <= pieces_[index].timelineStart + kGapDelaySec)
    index--;
  here_ = {index, base};
  const TimelinePiece& piece = pieces_[index];
  from_ = std::clamp(at - lead, piece.timelineStart, piece.timelineEnd);
  return true;
}

bool VideoFeed::next(Place& place, bool loop) const
{
  if (place.piece + 1 < pieces_.size()) {
    place.piece++;
    return true;
  }
  if (!loop || length_ <= 0)
    return false;
  place.piece = 0;
  place.base += length_;
  return true;
}

Picture VideoFeed::blankAt(double time)
{
  Picture picture;
  picture.time = time;
  picture.frame.serial = ++serial_;
  picture.frame.blank = true;
  picture.frame.width = width_;
  picture.frame.height = height_;
  return picture;
}

bool VideoFeed::toPicture(ff::FramePtr owned, const Place& place, Picture& out)
{
  std::shared_ptr<AVFrame> frame(owned.release(), ff::FrameDeleter{});
  const TimelinePiece& piece = pieces_[place.piece];
  out = {};
  // The picture on screen at a cut may have begun before it.
  const double at =
      std::max(piece.timelineStart, piece.timelineStart + (reader_->seconds(*frame) - piece.sourceStart));
  out.time = place.base + at;
  VideoFrame& target = out.frame;
  target.serial = ++serial_;
  target.timelineSec = at;
  target.width = frame->width;
  target.height = frame->height;
  target.matrix = matrixOf(*frame);
  target.transfer = transferOf(*frame);
  target.fullRange = frame->color_range == AVCOL_RANGE_JPEG;
  if (frame->hw_frames_ctx && hw::exportFrame(frame, target))
    return true;

  ff::FramePtr software = toSystemMemory(*frame, error_);
  if (!software)
    return false;
  const AVPixFmtDescriptor* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(software->format));
  const AVPixelFormat wanted = format && format->comp[0].depth > 8 ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12;
  if (software->format != wanted) {
    software = convertFrame(converter_, *software, wanted, software->width, software->height, error_);
    if (!software)
      return false;
  }
  std::shared_ptr<AVFrame> planes(software.release(), ff::FrameDeleter{});
  target.format = wanted == AV_PIX_FMT_P010 ? FrameFormat::P010 : FrameFormat::Nv12;
  for (int i = 0; i < 2; i++) {
    target.planes[i] = planes->data[i];
    target.strides[i] = planes->linesize[i];
  }
  target.hold = std::move(planes);
  return true;
}

bool VideoFeed::lastSkipped(Picture& out)
{
  if (!skipped_)
    return false;
  return toPicture(std::move(skipped_), here_, out);
}

VideoFeed::Result VideoFeed::step(bool loop, Picture& out)
{
  const auto advance = [&] {
    positioned_ = false;
    readyFrames_.clear();
    // A damaged file must not keep a looping timeline busy forever.
    if (emptyPieces_++ <= pieces_.size() && next(here_, loop)) {
      from_ = pieces_[here_.piece].timelineStart;
      return Result::Again;
    }
    ended_ = true;
    return Result::End;
  };
  if (ended_) {
    if (!loop || pieces_.empty())
      return Result::End;
    ended_ = false; // looping was turned on after the last picture
    return advance();
  }

  const TimelinePiece& piece = pieces_[here_.piece];
  if (piece.gap || !hasVideo_) {
    out = blankAt(here_.base + piece.timelineStart + (here_.piece > 0 ? kGapDelaySec : 0));
    out.frame.timelineSec = piece.timelineStart;
    emptyPieces_ = 0;
    advance();
    return Result::Picture;
  }
  if (!positioned_) {
    if (preparing_ && prepared_ == here_ && from_ <= piece.timelineStart) {
      std::swap(reader_, nextReader_);
      readyFrames_ = std::move(preparedFrames_);
      preparedFrames_.clear();
      preparing_ = false;
      const double jump = nextJump(loop);
      if (jump < 0 || jump - here_.base - piece.timelineStart > kKeepReaderSec) {
        retiredFrames_ += nextReader_->framesDecoded();
        nextReader_.reset();
      }
    } else {
      const double source = piece.sourceStart + (from_ - piece.timelineStart);
      if (!reader_->seek(std::min(source, piece.sourceEnd() - kEndSlackSec * 1.5))) {
        error_ = reader_->error();
        return Result::Error;
      }
    }
    positioned_ = true;
  }

  ff::FramePtr frame;
  VideoReader::Result result = VideoReader::Result::Frame;
  if (!readyFrames_.empty()) {
    frame = std::move(readyFrames_.front());
    readyFrames_.pop_front();
  } else {
    result = reader_->step(frame);
  }
  switch (result) {
  case VideoReader::Result::Again: return Result::Again;
  case VideoReader::Result::Skipped: skipped_ = std::move(frame); return Result::Skipped;
  case VideoReader::Result::End: return advance(); // the file is shorter than the plan
  case VideoReader::Result::Error: error_ = reader_->error(); return Result::Error;
  case VideoReader::Result::Frame: break;
  }
  if (reader_->seconds(*frame) >= piece.sourceEnd() - kEndSlackSec)
    return advance();
  emptyPieces_ = 0;
  return toPicture(std::move(frame), here_, out) ? Result::Picture : Result::Error;
}

bool VideoFeed::jumpAfterHere(bool loop, Place& place) const
{
  place = here_;
  // At most one full pass: a plan of gaps only has no jump.
  for (size_t i = 0; i <= pieces_.size(); i++) {
    if (!next(place, loop))
      return false;
    if (!pieces_[place.piece].gap)
      return true;
  }
  return false;
}

double VideoFeed::nextJump(bool loop) const
{
  Place place;
  if (ended_ || !hasVideo_ || !jumpAfterHere(loop, place))
    return -1;
  return place.base + pieces_[place.piece].timelineStart;
}

bool VideoFeed::jumpPrepared(bool loop) const
{
  Place place;
  return !jumpAfterHere(loop, place) || (refusedSet_ && refused_ == place) ||
         (preparing_ && prepared_ == place && preparedFrames_.size() >= kPreparedPictures);
}

void VideoFeed::prepareJump(bool loop)
{
  Place place;
  if (!jumpAfterHere(loop, place))
    return;
  const TimelinePiece& piece = pieces_[place.piece];
  if (!preparing_ || !(prepared_ == place)) {
    preparedFrames_.clear();
    preparing_ = false;
    std::string error;
    if (!nextReader_)
      nextReader_ = newReader(error);
    if (!nextReader_ || !nextReader_->seek(piece.sourceStart)) {
      ff::log("[media] could not prepare a cut: " + error);
      nextReader_.reset();
      refused_ = place;
      refusedSet_ = true;
      return;
    }
    prepared_ = place;
    preparing_ = true;
    return;
  }
  ff::FramePtr frame;
  switch (nextReader_->step(frame)) {
  case VideoReader::Result::Frame: preparedFrames_.push_back(std::move(frame)); break;
  case VideoReader::Result::End:
  case VideoReader::Result::Error:
    // Shorter than kPreparedPictures: fill up so the preparation counts as done.
    while (preparedFrames_.size() < kPreparedPictures && !preparedFrames_.empty())
      preparedFrames_.push_back(ff::FramePtr(av_frame_clone(preparedFrames_.back().get())));
    if (preparedFrames_.empty()) {
      preparing_ = false;
      refused_ = place;
      refusedSet_ = true;
    }
    break;
  case VideoReader::Result::Again:
  case VideoReader::Result::Skipped: break;
  }
}

} // namespace shard::media
