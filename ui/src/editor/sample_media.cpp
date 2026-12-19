// Media for the sample library: drawn pictures, a clock instead of a decoder
// and an export that only pretends. Everything happens inside update(), so a
// screenshot that waits until nothing moves sees the finished state.
#include "editor/editor_media.h"

#include "services/fake_services.h"
#include "services/text.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <utility>

namespace shard::ui::editor {

namespace {

constexpr double kPictureRate = 15; // drawn pictures per second of video
constexpr int kPictureHeight = 360;
constexpr size_t kStillsPerUpdate = 16;
constexpr double kPrepareSeconds = 0.4, kEncodeSeconds = 2.5;

class SampleMedia final : public EditorMedia {
public:
  SampleMedia(uint32_t seed, media::MediaInfo info, std::function<double()> clock)
      : seed_(seed), info_(std::move(info)), clock_(std::move(clock)), plan_(media::TimelinePlan::wholeFile(info_))
  {
  }

  void open(const std::string& path) override
  {
    path_ = path;
    opened_ = true;
  }
  void setFile(const std::string& path) override { path_ = path; }
  void close() override { playing_ = false; }
  State state() const override { return ready_ ? State::Ready : State::Loading; }
  std::string error() const override { return {}; }
  media::MediaInfo info() const override { return info_; }

  void setPlan(const media::TimelinePlan& plan) override
  {
    plan_ = plan;
    position_ = std::min(position_, plan_.end());
    drawn_ = -1; // the same time may show another part of the source now
  }
  void play() override
  {
    if (ended())
      position_ = 0;
    playing_ = true;
    since_ = clock_();
  }
  void pause() override
  {
    advance();
    playing_ = false;
  }
  bool playing() const override { return playing_; }
  bool ended() const override { return position_ >= plan_.end() - 1e-6; }
  void seek(double seconds) override
  {
    position_ = std::clamp(seconds, 0.0, plan_.end());
    since_ = clock_();
  }
  void step(int frames) override
  {
    const double fps = info_.video && info_.video->fps > 0 ? info_.video->fps : 30;
    seek(position_ + frames / fps);
  }
  double position() const override { return position_; }
  void setVolume(double) override {}
  void setMuted(bool) override {}
  void setRate(double rate) override
  {
    advance();
    rate_ = rate;
  }
  void setLoop(bool loop) override { loop_ = loop; }

  bool update() override
  {
    bool changed = false;
    if (opened_ && !ready_) {
      ready_ = changed = true;
    }
    if (playing_) {
      advance();
      changed = true;
    }
    changed = drawPicture() || changed;
    changed = makeStills() || changed;
    changed = moveExport() || changed;
    return changed;
  }

  VideoSurface& surface() override { return surface_; }
  PlaybackReport report() const override { return {"sample pictures", false, frames_, frames_, 0, 0}; }

  services::CancelToken stills(std::vector<double> times, int maxWidth, int maxHeight,
                               std::function<void(size_t, media::Image&&)> frame) override
  {
    auto request = std::make_shared<StillRequest>(StillRequest{std::move(times), maxWidth, maxHeight, std::move(frame)});
    requests_.push_back(request);
    return services::CancelToken([request] { request->times.clear(); });
  }

  bool startExport(const media::TimelinePlan& plan, const contract::ExportSettings& settings, const std::string& outputDir,
                   std::function<void(const ExportProgress&)> progress, std::function<void(const ExportResult&)> done,
                   std::string& error) override
  {
    if (export_) {
      error = "An export is already running.";
      return false;
    }
    Export job;
    job.started = clock_();
    job.progress = std::move(progress);
    job.done = std::move(done);
    std::string stem = services::fromPath(services::toPath(path_).stem());
    job.path = services::joinPath(outputDir, stem + "-edited.mp4");
    // About the bitrate of the source, never above the limit.
    const double seconds = plan.end();
    const double source = info_.durationSec > 0 ? static_cast<double>(info_.sizeBytes) / info_.durationSec : 3e6;
    job.sizeMb = std::min(settings.targetMb > 0 ? settings.targetMb * 0.92 : 1e9, source * seconds / (1024 * 1024));
    job.sizeMb = std::round(job.sizeMb * 100) / 100;
    export_ = std::move(job);
    return true;
  }

  void cancelExport() override
  {
    if (export_)
      export_->cancelled = true;
  }

private:
  struct StillRequest {
    std::vector<double> times;
    int maxWidth = 0, maxHeight = 0;
    std::function<void(size_t, media::Image&&)> frame;
    size_t next = 0;
  };
  struct Export {
    double started = 0;
    std::function<void(const ExportProgress&)> progress;
    std::function<void(const ExportResult&)> done;
    std::string path;
    double sizeMb = 0;
    double shown = -1;
    bool cancelled = false;
  };

  void advance()
  {
    const double now = clock_();
    if (playing_) {
      position_ += (now - since_) * rate_;
      if (position_ >= plan_.end()) {
        position_ = loop_ && plan_.end() > 0 ? std::fmod(position_, plan_.end()) : plan_.end();
        playing_ = loop_;
      }
    }
    since_ = now;
  }

  // The source second under the playhead, or nothing in a gap.
  std::optional<double> sourceAt(double time) const
  {
    for (const media::Segment& segment : plan_.video)
      if (time >= segment.timelineStart - 1e-6 && time < segment.timelineStart + segment.sourceEnd - segment.sourceStart)
        return segment.sourceStart + (time - segment.timelineStart);
    return std::nullopt;
  }

  bool drawPicture()
  {
    if (!ready_)
      return false;
    const std::optional<double> source = sourceAt(position_);
    const double key = source ? std::floor(*source * kPictureRate) : -2;
    if (key == drawn_)
      return false;
    drawn_ = key;
    media::VideoFrame frame;
    frame.serial = ++frames_;
    frame.timelineSec = position_;
    if (!source) {
      frame.blank = true;
      surface_.set(std::move(frame));
      return true;
    }
    const int width = info_.video ? info_.video->width : 1920;
    const int height = info_.video ? info_.video->height : 1080;
    auto image = std::make_shared<media::Image>(
        services::fakeFrame(seed_, key / kPictureRate, std::max(1, kPictureHeight * width / std::max(1, height)), kPictureHeight));
    frame.width = image->width;
    frame.height = image->height;
    frame.format = media::FrameFormat::Bgra;
    frame.fullRange = true;
    frame.planes[0] = image->bgra.data();
    frame.strides[0] = image->width * 4;
    frame.hold = image;
    surface_.set(std::move(frame));
    return true;
  }

  bool makeStills()
  {
    size_t made = 0;
    while (!requests_.empty() && made < kStillsPerUpdate) {
      StillRequest& request = *requests_.front();
      if (request.next >= request.times.size()) {
        requests_.pop_front();
        continue;
      }
      const double ratio = info_.video && info_.video->height > 0 ? double(info_.video->width) / info_.video->height : 16.0 / 9;
      int width = request.maxWidth, height = static_cast<int>(std::lround(width / ratio));
      if (height > request.maxHeight) {
        height = request.maxHeight;
        width = static_cast<int>(std::lround(height * ratio));
      }
      const size_t index = request.next++;
      request.frame(index, services::fakeFrame(seed_, request.times[index], width, height));
      ++made;
    }
    return made > 0 || !requests_.empty();
  }

  bool moveExport()
  {
    if (!export_)
      return false;
    Export& job = *export_;
    const double elapsed = clock_() - job.started;
    if (job.cancelled || elapsed >= kPrepareSeconds + kEncodeSeconds) {
      ExportResult result;
      result.cancelled = job.cancelled;
      result.ok = !job.cancelled;
      result.error = job.cancelled ? "Export cancelled" : "";
      result.path = job.cancelled ? "" : job.path;
      result.sizeMb = job.cancelled ? 0 : job.sizeMb;
      auto done = std::move(job.done);
      export_.reset();
      if (done)
        done(result);
      return true;
    }
    ExportProgress progress;
    progress.phase = elapsed < kPrepareSeconds ? "Preparing export" : "Encoding";
    progress.percent = elapsed < kPrepareSeconds ? 0 : std::floor((elapsed - kPrepareSeconds) / kEncodeSeconds * 100);
    if (elapsed >= kPrepareSeconds)
      progress.secondsLeft = std::ceil(kPrepareSeconds + kEncodeSeconds - elapsed);
    if (progress.percent != job.shown && job.progress) {
      job.shown = progress.percent;
      job.progress(progress);
    }
    return true;
  }

  uint32_t seed_;
  media::MediaInfo info_;
  std::function<double()> clock_;
  std::string path_;
  bool opened_ = false, ready_ = false, playing_ = false, loop_ = false;
  media::TimelinePlan plan_;
  double position_ = 0, since_ = 0, rate_ = 1, drawn_ = -1;
  uint64_t frames_ = 0;
  VideoSurface surface_;
  std::deque<std::shared_ptr<StillRequest>> requests_;
  std::optional<Export> export_;
};

} // namespace

std::unique_ptr<EditorMedia> createSampleMedia(uint32_t seed, const media::MediaInfo& info, std::function<double()> clock)
{
  return std::make_unique<SampleMedia>(seed, info, std::move(clock));
}

} // namespace shard::ui::editor
