#include "editor/clip_export.h"

#include "app/app.h"
#include "editor/clip_media.h"
#include "editor/export_result.h"
#include "runtime/runtime.h"
#include "services/text.h"
#include "widgets/dialog.h"
#include "widgets/dom.h"
#include "widgets/toast.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace shard::ui::editor {

namespace {

void showImage(VideoSurface& surface, media::Image&& image)
{
  auto picture = std::make_shared<media::Image>(std::move(image));
  media::VideoFrame frame;
  frame.serial = 1;
  frame.width = picture->width;
  frame.height = picture->height;
  frame.format = media::FrameFormat::Bgra;
  frame.fullRange = true;
  frame.planes[0] = picture->bgra.data();
  frame.strides[0] = picture->width * 4;
  frame.hold = picture;
  surface.set(std::move(frame));
}

ClipExport* g_running = nullptr;
services::Signal<> g_runningChanged;
std::unique_ptr<ClipExport> g_kept; // runs without a page

} // namespace

ClipExport* runningExport() { return g_running; }
services::Signal<>& runningExportChanged() { return g_runningChanged; }

void keepExporting(std::unique_ptr<ClipExport> running)
{
  if (!running || !running->running())
    return;
  running->owner_ = [] { return nullptr; };
  running->changed_ = [] {};
  g_kept = std::move(running);
}

bool keptExportMayQuit(std::function<void()> quit)
{
  return !g_kept || g_kept->mayLeave(View::Leaving::Quit, std::move(quit));
}

void stopKeptExport() { g_kept.reset(); }

ClipExport::ClipExport(Runtime& runtime, std::function<Rml::Element*()> owner, std::function<void()> changed)
    : runtime_(runtime), owner_(std::move(owner)), changed_(std::move(changed))
{
}

ClipExport::~ClipExport()
{
  *alive_ = false;
  still_.cancel();
  if (g_running == this) {
    g_running = nullptr;
    g_runningChanged.emit();
  }
}

void ClipExport::start(const contract::ClipRecord& clip, const media::TimelinePlan& plan)
{
  if (g_running) {
    toast("Another export is running. Wait for it, or cancel it first.");
    return;
  }
  still_.cancel();
  clip_ = clip;
  firstPicture_ = plan.video.empty() ? -1 : plan.video.front().sourceStart;
  media_ = createClipMedia(runtime_, clip);
  media_->setFile(clip.path);
  pump_ = runtime_.onFrame([this] { return media_->update(); });

  const contract::Settings& settings = app::services().settings().get();
  std::string base = dom::trimmed(settings.storage.clipsDir);
  if (base.empty())
    base = app::services().storage().defaultClipsFolder();
  const auto alive = alive_;
  std::string error;
  running_ = media_->startExport(
      plan, settings.exportSettings, services::joinPath(base, "editor"),
      [this, alive](const ExportProgress& update) {
        if (*alive)
          progress(update);
      },
      [this, alive](const ExportResult& result) {
        // Not from inside the media's update(), which this may replace.
        runtime::post([this, alive, result] {
          if (*alive)
            done(result);
        });
      },
      error);
  if (!running_) {
    ExportResult failed;
    failed.error = error;
    done(failed);
    return;
  }
  percent_ = 0;
  text_ = "Preparing export";
  report();
}

void ClipExport::cancel()
{
  if (running_)
    media_->cancelExport();
}

void ClipExport::report()
{
  if (running_)
    g_running = this;
  else if (g_running == this)
    g_running = nullptr;
  changed_();
  g_runningChanged.emit();
}

void ClipExport::progress(const ExportProgress& update)
{
  percent_ = static_cast<float>(std::clamp(update.percent, 0.0, 100.0));
  text_ = update.phase + " " + std::to_string(static_cast<int>(percent_)) + "%";
  if (update.secondsLeft && *update.secondsLeft >= 1)
    text_ += ", " + std::to_string(static_cast<long long>(std::ceil(*update.secondsLeft))) + "s left";
  report();
}

void ClipExport::done(const ExportResult& result)
{
  running_ = false;
  Overlays::get().close(question_); // nothing left to stop
  if (g_kept.get() == this) // this function still needs the object
    runtime::post([] {
      if (g_kept && !g_kept->running())
        g_kept.reset();
    });
  report();
  if (result.cancelled) {
    pump_.reset();
    return; // cancelling ends quietly
  }

  Rml::Element* owner = owner_();
  Router& router = runtime_.router();
  const auto open = [&router](const std::string& id) { router.go("library", {{"clip", id}}); };
  if (result.ok)
    app::services().library().addExport(result.path, clip_.game, [hidden = !owner, open](const services::Result<contract::ClipRecord>& added) {
      if (!added)
        toast("The export was saved, but could not be added to the library: " + added.error(), ToastKind::Error);
      else if (hidden)
        toast("The export is finished.", ToastKind::Ok, {"Show", [open, id = added->id] { open(id); }});
    });
  if (!owner) {
    if (!result.ok)
      toast("The export failed: " + result.error, ToastKind::Error);
    pump_.reset();
    return;
  }

  auto picture = std::make_shared<VideoSurface>();
  if (result.ok && firstPicture_ >= 0)
    still_ = media_->stills({firstPicture_}, 640, 360, [picture, rt = &runtime_](size_t, media::Image&& image) {
      showImage(*picture, std::move(image));
      rt->requestFrame();
    });
  openExportResult(owner, result, std::move(picture), {.open = open, .library = [open, id = clip_.id] { open(id); }});
}

bool ClipExport::mayLeave(View::Leaving why, std::function<void()> leave)
{
  if (!running_)
    return true;
  if (Overlays::get().isOpen(question_))
    return false;
  const bool quit = why == View::Leaving::Quit;
  question_ = confirm({.title = quit ? "Quit and stop the export?" : "Stop the export?",
                       .text = quit ? "An export is still running. Quitting stops it." : "An export is still running. Leaving stops it.",
                       .confirm = quit ? "Quit" : "Stop export",
                       .cancel = "Keep exporting",
                       .danger = true,
                       .owner = owner_()},
                      [this, alive = alive_, leave = std::move(leave)](Answer answer) {
                        if (answer != Answer::Confirm || !*alive)
                          return;
                        cancel();
                        leave();
                      });
  return false;
}

} // namespace shard::ui::editor
