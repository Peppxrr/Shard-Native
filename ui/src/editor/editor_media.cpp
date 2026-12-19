// The editor's media on shard/media and the shard-export worker.
#include "editor/editor_media.h"

#include "platform/environment.h"
#include "render/renderer.h"
#include "runtime/tasks.h"
#include "services/text.h"

#include "shard/export/protocol.h"
#include "shard/media/player.h"

#include <atomic>
#include <filesystem>
#include <utility>
#include <vector>

namespace shard::ui::editor {

namespace {

#ifdef _WIN32
constexpr const char* kWorkerName = "shard-export.exe";
#else
constexpr const char* kWorkerName = "shard-export";
#endif

// Next to the app when installed; in its own folder in a build tree.
std::string findWorker()
{
  const std::filesystem::path app = services::toPath(platform::executablePath()).parent_path();
  for (const std::filesystem::path& folder : {app, app.parent_path() / "export"}) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(folder / kWorkerName, ec))
      return services::fromPath(folder / kWorkerName);
  }
  return services::fromPath(app / kWorkerName);
}

class PlayerMedia;
// The renderer tells everyone when its device goes away, and has no way to
// stop telling. One listener serves everything that plays.
std::vector<PlayerMedia*> g_open;
Renderer* g_listening = nullptr;

class PlayerMedia final : public EditorMedia {
public:
  PlayerMedia(Renderer& renderer, std::function<void()> wake, std::string worker)
      : renderer_(renderer), wake_(std::move(wake)), worker_(std::move(worker))
  {
    g_open.push_back(this);
    if (g_listening != &renderer) {
      g_listening = &renderer;
      renderer.onDeviceLost([] {
        for (PlayerMedia* media : g_open)
          media->deviceLost();
      });
    }
  }

  ~PlayerMedia() override
  {
    std::erase(g_open, this);
    *alive_ = false;
    client_.reset();
    surface_.clear();
    player_.reset();
  }

  void open(const std::string& path) override
  {
    path_ = path;
    start();
  }

  void setFile(const std::string& path) override { path_ = path; }

  void close() override
  {
    if (player_) {
      position_ = player_->position();
      playing_ = false;
    }
    surface_.clear();
    player_.reset();
  }

  State state() const override
  {
    if (!player_)
      return failed_.empty() ? State::Loading : State::Failed;
    switch (player_->state()) {
    case media::PlayerState::Ready: return State::Ready;
    case media::PlayerState::Error: return State::Failed;
    default: return State::Loading;
    }
  }
  std::string error() const override { return player_ ? player_->error() : failed_; }
  media::MediaInfo info() const override { return player_ ? player_->info() : info_; }

  void setPlan(const media::TimelinePlan& plan) override
  {
    plan_ = plan;
    if (player_)
      player_->setPlan(plan);
  }
  void play() override { playing_ = true; if (player_) player_->play(); }
  void pause() override { playing_ = false; if (player_) player_->pause(); }
  bool playing() const override { return player_ ? player_->playing() : false; }
  bool ended() const override { return player_ && player_->ended(); }
  void seek(double seconds) override
  {
    position_ = seconds;
    if (player_)
      player_->seek(seconds);
  }
  void step(int frames) override { if (player_) player_->step(frames); }
  double position() const override { return player_ ? player_->position() : position_; }
  void setVolume(double volume) override { volume_ = volume; if (player_) player_->setVolume(volume); }
  void setMuted(bool muted) override { muted_ = muted; if (player_) player_->setMuted(muted); }
  void setRate(double rate) override { rate_ = rate; if (player_) player_->setRate(rate); }
  void setLoop(bool loop) override { loop_ = loop; if (player_) player_->setLoop(loop); }

  bool update() override
  {
    if (!player_ && lost_ && failed_.empty()) {
      lost_ = false;
      start();
    }
    if (!player_)
      return false;
    bool changed = false;
    const media::PlayerState now = player_->state();
    if (now != shown_) {
      shown_ = now;
      changed = true;
      if (now == media::PlayerState::Ready)
        info_ = player_->info();
    }
    media::VideoFrame frame;
    if (player_->frame(frame)) {
      surface_.set(std::move(frame));
      changed = true;
    }
    if (player_->playing()) {
      position_ = player_->position();
      changed = true;
    }
    return changed;
  }

  VideoSurface& surface() override { return surface_; }

  PlaybackReport report() const override
  {
    PlaybackReport report;
    if (!player_)
      return report;
    const media::PlaybackStats stats = player_->stats();
    report.decoder = stats.decoder;
    report.hardware = stats.hardware;
    report.framesDecoded = stats.framesDecoded;
    report.framesPresented = stats.framesPresented;
    report.framesDropped = stats.framesDropped;
    report.lastSeekMs = stats.lastSeekMs;
    return report;
  }

  services::CancelToken stills(std::vector<double> times, int maxWidth, int maxHeight,
                               std::function<void(size_t, media::Image&&)> frame) override
  {
    auto stopped = std::make_shared<std::atomic<bool>>(false);
    auto job = std::make_shared<runtime::Job>(runtime::background(
        [path = path_, times = std::move(times), maxWidth, maxHeight, frame, stopped](const std::atomic<bool>& cancelled) {
          std::string ignored; // a filmstrip with holes is still useful
          media::extractFrames(
              path, times, maxWidth, maxHeight,
              [&](size_t index, media::Image&& image) {
                runtime::post([frame, stopped, index, image = std::make_shared<media::Image>(std::move(image))] {
                  if (!*stopped)
                    frame(index, std::move(*image));
                });
              },
              ignored, [&] { return cancelled.load() || stopped->load(); });
        }));
    return services::CancelToken([job, stopped] {
      *stopped = true;
      job->cancel();
    });
  }

  bool startExport(const media::TimelinePlan& plan, const contract::ExportSettings& settings, const std::string& outputDir,
                   std::function<void(const ExportProgress&)> progress, std::function<void(const ExportResult&)> done,
                   std::string& error) override
  {
    if (client_ && client_->busy()) {
      error = "An export is already running.";
      return false;
    }
    const auto alive = alive_;
    exporter::ExportClient::Events events;
    events.update = [alive, progress](const exporter::ExportUpdate& update) {
      ExportProgress shown{update.phase, update.percent, update.etaSec};
      runtime::post([alive, progress, shown] {
        if (*alive && progress)
          progress(shown);
      });
    };
    events.done = [alive, done](const exporter::ExportOutcome& outcome) {
      ExportResult result{outcome.ok, outcome.cancelled, outcome.error, outcome.path, outcome.sizeMb, outcome.overTarget};
      runtime::post([alive, done, result] {
        if (*alive && done)
          done(result);
      });
    };
    client_ = std::make_unique<exporter::ExportClient>(worker_, std::move(events));
    exporter::ExportJob job;
    job.input = path_;
    job.outputDir = outputDir;
    job.plan = plan;
    job.settings = settings;
    return client_->start(std::move(job), error);
  }

  void cancelExport() override
  {
    if (client_)
      client_->cancel();
  }

private:
  void start()
  {
    failed_.clear();
    const media::GpuContext gpu = renderer_.gpuContext();
    player_ = media::Player::create(gpu);
    if (!player_) {
      failed_ = "The video cannot be played on this PC.";
      return;
    }
    if (wake_)
      player_->setWake(wake_);
    player_->setVolume(volume_);
    player_->setMuted(muted_);
    player_->setRate(rate_);
    player_->setLoop(loop_);
    player_->open(path_);
    if (!plan_.video.empty() || !plan_.audio.empty())
      player_->setPlan(plan_);
    if (position_ > 0)
      player_->seek(position_);
    if (playing_)
      player_->play();
    shown_ = media::PlayerState::Empty;
  }

  // Decoder surfaces live on the renderer's device; they have to go with it.
  // update() starts over on the new device.
  void deviceLost()
  {
    if (!player_)
      return;
    position_ = player_->position();
    playing_ = player_->playing();
    surface_.clear();
    player_.reset();
    lost_ = true;
  }

  Renderer& renderer_;
  std::function<void()> wake_;
  std::string worker_;
  std::unique_ptr<media::Player> player_;
  std::unique_ptr<exporter::ExportClient> client_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  VideoSurface surface_;
  std::string path_, failed_;
  media::MediaInfo info_;
  media::TimelinePlan plan_;
  media::PlayerState shown_ = media::PlayerState::Empty;
  double position_ = 0, volume_ = 1, rate_ = 1;
  bool muted_ = false, playing_ = false, loop_ = false, lost_ = false;
};

} // namespace

std::unique_ptr<EditorMedia> createEditorMedia(Renderer& renderer, std::function<void()> wake, std::string worker)
{
  return std::make_unique<PlayerMedia>(renderer, std::move(wake), worker.empty() ? findWorker() : std::move(worker));
}

} // namespace shard::ui::editor
