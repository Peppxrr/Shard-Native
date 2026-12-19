#include "capture/linux/desktop_stream.h"

#include <algorithm>

namespace shard::capture {

namespace {

// 8-bit RGB in the order desktops prefer. Alpha of a desktop is meaningless
// and never read.
constexpr uint32_t kFormats[] = {gpu::kDrmXrgb8888, gpu::kDrmArgb8888, gpu::kDrmXbgr8888, gpu::kDrmAbgr8888};

// SourceManager rebuilds its sources after wake-ups and settings changes. The
// session survives that, or every rebuild would blink and cost a new one.
constexpr int64_t kLingerMs = 5000;
// A session younger than this is not replaced on request: the request was made
// for its predecessor.
constexpr int64_t kMinSessionMs = 10000;
constexpr int64_t kFirstRetryMs = 3000;
constexpr int64_t kLastRetryMs = 60000;

} // namespace

FormatOffers::FormatOffers(const std::vector<StreamFormat>& importable)
{
  for (const uint32_t drm : kFormats) {
    const auto known =
        std::find_if(importable.begin(), importable.end(), [&](const StreamFormat& format) { return format.drm == drm; });
    formats_.push_back({drm, known == importable.end() ? std::vector<uint64_t>{} : known->modifiers});
  }
}

std::vector<StreamFormat> FormatOffers::list() const
{
  std::vector<StreamFormat> out;
  for (const auto& format : formats_)
    if (!format.modifiers.empty())
      out.push_back(format);
  for (const auto& format : formats_)
    out.push_back({format.drm, {}});
  return out;
}

bool FormatOffers::reject(uint32_t drm, uint64_t modifier)
{
  for (auto& format : formats_)
    if (format.drm == drm)
      return std::erase(format.modifiers, modifier) > 0;
  return false;
}

bool FormatOffers::sharedMemoryOnly() const
{
  return std::all_of(formats_.begin(), formats_.end(), [](const StreamFormat& f) { return f.modifiers.empty(); });
}

FrameCopy planFrameCopy(uint32_t bufferWidth, uint32_t bufferHeight, const std::optional<StreamCrop>& crop,
                        StreamTransform transform)
{
  int left = 0, top = 0;
  int w = static_cast<int>(bufferWidth), h = static_cast<int>(bufferHeight);
  if (crop) {
    const int64_t right = std::min<int64_t>(int64_t{crop->x} + crop->width, w);
    const int64_t bottom = std::min<int64_t>(int64_t{crop->y} + crop->height, h);
    if (crop->x >= 0 && crop->y >= 0 && right > crop->x && bottom > crop->y) {
      left = crop->x;
      top = crop->y;
      w = static_cast<int>(right - left);
      h = static_cast<int>(bottom - top);
    }
  }
  FrameCopy copy;
  const auto set = [&](bool turned, int x, int y, int xx, int xy, int yx, int yy) {
    copy.width = static_cast<uint32_t>(turned ? h : w);
    copy.height = static_cast<uint32_t>(turned ? w : h);
    copy.originX = left + x;
    copy.originY = top + y;
    copy.stepX[0] = xx, copy.stepX[1] = xy;
    copy.stepY[0] = yx, copy.stepY[1] = yy;
  };
  // The transform was applied to the buffer counter-clockwise, so it is undone
  // clockwise.
  switch (transform) {
  case StreamTransform::Rotated90: set(true, 0, h - 1, 0, -1, 1, 0); break;
  case StreamTransform::Rotated180: set(false, w - 1, h - 1, -1, 0, 0, -1); break;
  case StreamTransform::Rotated270: set(true, w - 1, 0, 0, 1, -1, 0); break;
  case StreamTransform::Flipped: set(false, w - 1, 0, -1, 0, 0, 1); break;
  case StreamTransform::Flipped90: set(true, 0, 0, 0, 1, 1, 0); break;
  case StreamTransform::Flipped180: set(false, 0, h - 1, 1, 0, 0, -1); break;
  case StreamTransform::Flipped270: set(true, w - 1, h - 1, 0, -1, -1, 0); break;
  default: set(false, 0, 0, 1, 0, 0, 1); break;
  }
  return copy;
}

int64_t frameTimeUs(int64_t ptsNs, uint64_t queuedNs, int64_t nowUs)
{
  const auto plausible = [&](int64_t us) { return us > nowUs - 2'000'000 && us <= nowUs + 100'000; };
  if (ptsNs > 0 && plausible(ptsNs / 1000))
    return std::min(ptsNs / 1000, nowUs);
  if (queuedNs > 0 && queuedNs < (uint64_t{1} << 63) && plausible(static_cast<int64_t>(queuedNs / 1000)))
    return std::min(static_cast<int64_t>(queuedNs / 1000), nowUs);
  return nowUs;
}

void DesktopSession::want(bool wanted, int monitor, int64_t nowMs)
{
  if (wanted && monitor != monitor_ && (state_ == State::Denied || state_ == State::Stopped || state_ == State::Failed))
    state_ = State::Idle; // another monitor is another question
  if (wanted && !wanted_ && state_ == State::Stopped && nowMs - unwantedSinceMs_ >= kLingerMs)
    state_ = State::Idle; // a new game, long after the user stopped the sharing
  if (!wanted && wanted_)
    unwantedSinceMs_ = nowMs;
  wanted_ = wanted;
  if (wanted)
    monitor_ = monitor;
}

void DesktopSession::open()
{
  state_ = State::Connecting;
  sessionMonitor_ = monitor_;
  restartRequested_ = false;
}

DesktopSession::Action DesktopSession::next(int64_t nowMs)
{
  const bool restart = restartRequested_;
  restartRequested_ = false;
  switch (state_) {
  case State::Idle:
    if (!wanted_)
      return Action::None;
    open();
    return Action::Open;
  case State::Failed:
    if (!wanted_) {
      state_ = State::Idle;
      return Action::None;
    }
    if (nowMs < retryAtMs_)
      return Action::None;
    open();
    return Action::Open;
  case State::Connecting:
  case State::Streaming: {
    if (!wanted_) {
      if (nowMs - unwantedSinceMs_ < kLingerMs)
        return Action::None;
      state_ = State::Idle;
      return Action::Close;
    }
    const bool replace = monitor_ != sessionMonitor_ ||
                         (restart && state_ == State::Streaming && nowMs - openedMs_ >= kMinSessionMs);
    if (!replace)
      return Action::None;
    open();
    return Action::Reopen;
  }
  default:
    return Action::None;
  }
}

void DesktopSession::opened(int64_t nowMs)
{
  state_ = State::Streaming;
  openedMs_ = nowMs;
  retryDelayMs_ = 0;
  failure_.clear();
}

void DesktopSession::denied() { state_ = State::Denied; }

void DesktopSession::stopped() { state_ = State::Stopped; }

void DesktopSession::failed(std::string reason, int64_t nowMs)
{
  state_ = State::Failed;
  failure_ = std::move(reason);
  retryDelayMs_ = std::clamp(retryDelayMs_ * 2, kFirstRetryMs, kLastRetryMs);
  retryAtMs_ = nowMs + retryDelayMs_;
}

std::string DesktopSession::reason() const
{
  switch (state_) {
  case State::Connecting: return "portal_waiting";
  case State::Denied: return "portal_denied";
  case State::Stopped: return "portal_stopped";
  case State::Failed: return failure_;
  default: return {};
  }
}

} // namespace shard::capture
