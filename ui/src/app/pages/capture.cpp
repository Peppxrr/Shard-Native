// The Capture page: what is recorded now, the replay buffer as a timeline, and
// the latest clips. docs/UI-DESIGN.md "Capture".
#include "app/app.h"
#include "app/clean_up.h"
#include "app/clip_grid.h"
#include "app/format.h"
#include "app/pages/pages.h"
#include "app/pages/settings/logic.h"
#include "runtime/runtime.h"
#include "services/capture_model.h"
#include "services/core_messages.h"
#include "services/library_query.h"
#include "shard/util/duration.h"

#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <cmath>

namespace shard::ui::app {

namespace {

constexpr double kShortestClip = 5;

struct Preset {
  Rml::String label;
  double seconds = 0;
};
struct Mark {
  Rml::String label, edge;
  float at = 0;
  bool inner = false, visible = true;
};
struct Loss {
  float at = 0, width = 0;
  Rml::String text;
};
struct Notice {
  Rml::String text, detail, component;
  bool warning = false;
};
struct Card {
  Rml::String id, title, meta, thumb, badge, duration, kind, lag, cause;
  bool favorite = false;
};
struct Shortcut {
  Rml::String label, keys;
};
struct Fact {
  Rml::String name, value;
};

float percent(double part, double whole) { return whole > 0 ? static_cast<float>(std::clamp(part / whole * 100, 0.0, 100.0)) : 0; }

std::string videoSize(int width, int height) { return std::to_string(width) + " \xc3\x97 " + std::to_string(height); }

class CapturePage final : public View {
public:
  std::string source() const override { return "rml/capture.rml"; }

  void bind() override
  {
    clipSeconds_ = recall("capture.clip-seconds", 60.0);
    auto data = model("capture");
    if (auto s = data.RegisterStruct<Preset>()) {
      s.RegisterMember("label", &Preset::label);
      s.RegisterMember("seconds", &Preset::seconds);
    }
    if (auto s = data.RegisterStruct<Mark>()) {
      s.RegisterMember("label", &Mark::label);
      s.RegisterMember("edge", &Mark::edge);
      s.RegisterMember("at", &Mark::at);
      s.RegisterMember("inner", &Mark::inner);
      s.RegisterMember("visible", &Mark::visible);
    }
    if (auto s = data.RegisterStruct<Loss>()) {
      s.RegisterMember("at", &Loss::at);
      s.RegisterMember("width", &Loss::width);
      s.RegisterMember("text", &Loss::text);
    }
    if (auto s = data.RegisterStruct<Notice>()) {
      s.RegisterMember("text", &Notice::text);
      s.RegisterMember("detail", &Notice::detail);
      s.RegisterMember("component", &Notice::component);
      s.RegisterMember("warning", &Notice::warning);
    }
    if (auto s = data.RegisterStruct<Card>()) {
      s.RegisterMember("id", &Card::id);
      s.RegisterMember("title", &Card::title);
      s.RegisterMember("meta", &Card::meta);
      s.RegisterMember("thumb", &Card::thumb);
      s.RegisterMember("lag", &Card::lag);
      s.RegisterMember("cause", &Card::cause);
      s.RegisterMember("badge", &Card::badge);
      s.RegisterMember("duration", &Card::duration);
      s.RegisterMember("kind", &Card::kind);
      s.RegisterMember("favorite", &Card::favorite);
    }
    if (auto s = data.RegisterStruct<Shortcut>()) {
      s.RegisterMember("label", &Shortcut::label);
      s.RegisterMember("keys", &Shortcut::keys);
    }
    if (auto s = data.RegisterStruct<Fact>()) {
      s.RegisterMember("name", &Fact::name);
      s.RegisterMember("value", &Fact::value);
    }
    data.RegisterArray<std::vector<Preset>>();
    data.RegisterArray<std::vector<Mark>>();
    data.RegisterArray<std::vector<Loss>>();
    data.RegisterArray<std::vector<Notice>>();
    data.RegisterArray<std::vector<Card>>();
    data.RegisterArray<std::vector<Shortcut>>();
    data.RegisterArray<std::vector<Fact>>();

    data.Bind("name", &name_);
    data.Bind("detail", &detail_);
    data.Bind("icon", &icon_);
    data.Bind("kind", &kind_);
    data.Bind("hint", &hint_);
    data.Bind("hint_detail", &hintDetail_);
    data.Bind("hint_cause", &hintCause_);
    data.Bind("recording", &recording_);
    data.Bind("record_time", &recordTime_);
    data.Bind("saving", &saving_);
    data.Bind("can_save", &canSave_);
    data.Bind("can_record", &canRecord_);
    data.Bind("presets", &presets_);
    data.BindFunc("seconds", [this](Rml::Variant& out) { out = clipSeconds_; }, [this](const Rml::Variant& in) { chooseLength(in.Get<double>()); });
    data.Bind("buffering", &buffering_);
    data.Bind("filled", &filled_);
    data.Bind("marks", &marks_);
    data.Bind("losses", &losses_);
    data.Bind("clip_width", &clipWidth_);
    data.Bind("clip_label", &clipLabel_);
    data.Bind("clip_size", &clipSize_);
    data.Bind("label_right", &labelRight_);
    data.Bind("label_outside", &labelOutside_);
    data.Bind("idle_text", &idleText_);
    data.Bind("notices", &notices_);
    data.Bind("clips", &cards_);
    data.Bind("card_width", &cardWidth_);
    data.Bind("thumb_height", &thumbHeight_);
    data.Bind("empty_text", &emptyText_);
    data.Bind("hotkeys", &shortcuts_);
    data.Bind("video", &video_);
    data.Bind("storage", &storage_);
    data.Bind("storage_state", &storageState_);
    data.Bind("storage_notice", &storageNotice_);
    data.Bind("can_clean", &canClean_);
    data.Bind("cleaning", &cleaning_);

    auto action = [&](const char* name, std::function<void(const Rml::VariantList&)> run) {
      data.BindEventCallback(name, [run = std::move(run)](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { run(a); });
    };
    action("save", [this](const auto&) {
      if (canSave_ && !saving_)
        services().capture().saveClip(clipSeconds_);
    });
    action("record", [this](const auto&) {
      if (canRecord_)
        services().capture().toggleRecording();
    });
    action("open_clip", [this](const auto& a) { runtime().router().go("library", {{"clip", a.at(0).template Get<Rml::String>()}}); });
    action("clean_up", [this](const auto&) {
      askCleanUp(root(), [this, weak = std::weak_ptr<int>(alive_)](bool running, const std::string& error) {
        if (weak.expired())
          return;
        cleaning_ = running;
        storageError_ = error;
        showStorage();
      });
    });
    action("settings", [](const auto& a) { openSettings(a.at(0).template Get<Rml::String>()); });
    handle_ = data.GetModelHandle();

    auto& all = services();
    keep(all.capture().changed.subscribe([this](const auto&) { showCapture(); }));
    keep(all.library().changed.subscribe([this] { showClips(); }));
    keep(all.storage().changed.subscribe([this](const auto&) { showStorage(); }));
    keep(all.settings().changed.subscribe([this](const auto&) { showSettings(); showCapture(); }));
    keep(runtime().onFrame([this] { return fit(); }));
    showSettings();
    showStorage();
    showCapture();
    showClips();
  }

  void mounted() override
  {
    Rml::Element* buffer = find("#buffer");
    on(buffer, "mousedown", [this](Rml::Event& e) { if (e.GetParameter("button", 0) == 0) pickAt(e); });
    on(buffer, "drag", [this](Rml::Event& e) { pickAt(e); });
    on(buffer, "keydown", [this](Rml::Event& e) {
      const auto key = static_cast<Rml::Input::KeyIdentifier>(e.GetParameter("key_identifier", 0));
      const bool longer = key == Rml::Input::KI_LEFT || key == Rml::Input::KI_UP;
      if (!longer && key != Rml::Input::KI_RIGHT && key != Rml::Input::KI_DOWN)
        return;
      const double step = clipSeconds_ < 60 || (clipSeconds_ == 60 && !longer) ? 5 : clipSeconds_ < 300 ? 15 : 60;
      chooseLength(clipSeconds_ + (longer ? step : -step));
      e.StopPropagation();
    });
    if (recordClock_ == 0)
      recordClock_ = runtime::every(1, [this] { showClock(); });
  }
  void unmounted() override
  {
    runtime::cancelTimer(std::exchange(recordClock_, 0));
    alive_ = std::make_shared<int>();
  }

private:
  const services::CaptureStatus& status() const { return services().capture().status(); }

  // --- the replay buffer -----------------------------------------------------

  void pickAt(Rml::Event& event)
  {
    Rml::Element* buffer = event.GetCurrentElement();
    const float width = buffer->GetClientWidth();
    if (!buffering_ || width <= 0)
      return;
    const float x = event.GetParameter("mouse_x", 0.f) - buffer->GetAbsoluteLeft();
    double seconds = (1 - std::clamp(x / width, 0.f, 1.f)) * status().maxSeconds;
    // Whole steps, and a preset when the pointer is close to one.
    const double step = seconds < 60 ? 5 : seconds < 300 ? 10 : 30;
    const double near = status().maxSeconds * 8 * runtime().scale() / width;
    seconds = std::round(seconds / step) * step;
    for (const double preset : kClipLengths)
      if (std::abs(preset - seconds) <= near)
        seconds = preset;
    chooseLength(seconds);
  }

  void chooseLength(double seconds)
  {
    clipSeconds_ = std::clamp(std::round(seconds), kShortestClip, std::max(kShortestClip, status().maxSeconds));
    remember("capture.clip-seconds", clipSeconds_);
    showBuffer();
  }

  void showBuffer()
  {
    const services::CaptureStatus& capture = status();
    const double length = capture.maxSeconds;
    buffering_ = capture.replayActive && length > 0;
    filled_ = percent(capture.bufferedSeconds, length);

    presets_.clear();
    for (const double seconds : kClipLengths)
      if (seconds <= length)
        presets_.push_back({util::formatDuration(seconds), seconds});

    marks_.clear();
    marks_.push_back({util::formatDuration(length, true) + " ago", "start", 0, false, true});
    for (auto it = std::rbegin(kClipLengths); it != std::rend(kClipLengths); ++it)
      if (*it < length * 0.98)
        marks_.push_back({util::formatDuration(*it), "", 100 - percent(*it, length), true, true});
    marks_.push_back({"Now", "end", 100, false, true});
    thinMarks();

    losses_.clear();
    const double begin = length - capture.bufferedSeconds;
    for (const services::BufferLoss& loss : services::bufferLoss(capture))
      losses_.push_back({percent(begin + loss.start, length), percent(loss.end - loss.start, length),
                         std::to_string(std::llround(loss.frames)) + " frames dropped: " + services::perfCauseLabel(loss.cause)});

    clipWidth_ = percent(clipSeconds_, length);
    clipLabel_ = "Last " + util::formatDuration(clipSeconds_);
    if (capture.bufferedSeconds + 1 < clipSeconds_)
      clipSize_ = util::formatDuration(std::floor(capture.bufferedSeconds)) + " buffered so far";
    else if (capture.bufferedSeconds > 0)
      clipSize_ = "About " + bytesShort(capture.bufferedBytes / capture.bufferedSeconds * clipSeconds_);
    placeLabel();
    idleText_ = !capture.available ? "The capture core is not running"
                : capture.subject.kind == "none" ? "The replay buffer starts when a game runs"
                                                 : "The replay buffer is starting";
    dirty({"buffering", "filled", "presets", "seconds", "marks", "losses", "clip_width", "clip_label", "clip_size", "idle_text"});
  }

  // Labels that would touch the one to their right are left out.
  void thinMarks()
  {
    const float width = pageWidth_ > 0 ? pageWidth_ : 1200;
    float next = 1e9f;
    for (auto it = marks_.rbegin(); it != marks_.rend(); ++it) {
      const float x = it->at / 100 * width;
      const float half = it->edge.empty() ? 16.f : 0.f;
      it->visible = it->edge == "start" ? x + 60 < next : x + half + 8 < next;
      if (it->visible)
        next = it->edge == "end" ? x - 28 : x - half;
    }
  }

  // Inside the marked range while that has room, otherwise to its left.
  void placeLabel()
  {
    const float width = pageWidth_ > 0 ? pageWidth_ : 1200;
    const float range = clipWidth_ / 100 * width;
    labelOutside_ = range < 150;
    labelRight_ = labelOutside_ ? clipWidth_ : clipWidth_ - 180 / width * 100;
    dirty({"label_right", "label_outside"});
  }

  // --- the session -------------------------------------------------------------

  void showCapture()
  {
    const services::CaptureStatus& capture = status();
    const auto& core = services().core().status();
    const services::CaptureSubject& subject = capture.subject;
    kind_ = subject.kind;
    icon_ = subject.icon;
    name_ = core.phase == services::CorePhase::Failed ? "Capture stopped"
            : subject.kind == "none"                  ? "Nothing to capture"
                                                      : subject.title;
    if (core.phase == services::CorePhase::Failed) {
      detail_ = core.message;
    } else if (subject.kind == "none") {
      detail_ = capture.available ? "Start a game, or capture the desktop in Settings" : "Starting";
    } else {
      detail_ = subject.kind == "monitor" ? "Desktop capture" : services::captureMethodLabel(subject.method);
      if (detail_.empty())
        detail_ = "Connecting";
      if (subject.width > 0 && subject.height > 0)
        detail_ += ", " + videoSize(subject.width, subject.height);
      if (subject.fps > 0)
        detail_ += " at " + std::to_string(std::lround(subject.fps)) + " fps";
    }
    saving_ = capture.saving;
    recording_ = capture.recording;
    canSave_ = capture.available && capture.replayActive && capture.bufferedSeconds >= 1;
    canRecord_ = capture.available && (capture.recording || subject.kind != "none");

    hint_.clear();
    notices_.clear();
    for (const services::CaptureNotice& notice : capture.notices) {
      if (notice.id == "dropping-frames") {
        hint_ = notice.text;
        hintDetail_ = notice.detail;
        hintCause_ = capture.latest ? capture.latest->cause : "";
        continue;
      }
      const char* component = notice.id == "elevated-game"    ? "hotkeys-elevated-notice"
                              : notice.id == "screen-capture" ? "capture-method-notice"
                                                              : "notice";
      notices_.push_back({notice.text, notice.detail, component, notice.warning});
    }
    if (root()) {
      root()->SetAttribute("data-shard-state", capture.recording ? "recording" : subject.kind != "none" ? "capturing" : "idle");
      root()->SetAttribute("data-saving", capture.saving ? "true" : "false");
    }
    showClock();
    showBuffer();
    dirty({"name", "detail", "icon", "kind", "saving", "recording", "can_save", "can_record", "hint", "hint_detail", "hint_cause", "notices"});
  }

  void showClock()
  {
    const double since = status().recordingStartedAt;
    recordTime_ = since > 0 ? clock((nowMs() - since) / 1000) : "";
    dirty({"record_time"});
  }

  // --- below -------------------------------------------------------------------

  void showClips()
  {
    auto& library = services().library();
    const auto& clips = library.clips();
    const size_t count = std::min(clips.size(), static_cast<size_t>(columns_ * rows_));
    cards_.clear();
    for (size_t i = 0; i < count; ++i) {
      const contract::ClipRecord& clip = clips[i];
      const std::string when = services().system().formatDate(clip.createdAt, services::DateStyle::Relative);
      cards_.push_back({clip.id, services::clipDisplayName(clip), bytesShort(clip.sizeBytes) + " \xc2\xb7 " + when, clip.thumb,
                        clip.source == "recording" ? "Recording" : clip.source == "edited" ? "Edit" : "",
                        clock(clip.durationMs / 1000), clip.source, services::clipLagText(clip),
                        clip.lag ? clip.lag->cause : "", clip.protectedClip != 0});
    }
    emptyText_ = library.loaded() ? "Clips you save show up here." : "Loading clips";
    dirty({"clips", "empty_text"});
  }

  void showSettings()
  {
    const contract::Settings& settings = services().settings().get();
    shortcuts_.clear();
    for (const contract::HotkeyEntry& hotkey : settings.hotkeys)
      shortcuts_.push_back({hotkey.label.empty() ? "Untitled" : hotkey.label, hotkey.accelerator});
    const contract::VideoSettings& video = settings.video;
    video_.clear();
    video_.push_back({"Quality", qualityLabel(video)});
    if (video.custom || video.preset == "custom")
      video_.push_back({"Size", videoSize(video.width, video.height)});
    video_.push_back({"Frame rate", std::to_string(video.fps) + " fps"});
    video_.push_back({"Encoder", encoderLabel(video.encoder)});
    char target[32];
    std::snprintf(target, sizeof target, "%g MB", settings.exportSettings.targetMb);
    video_.push_back({"Export limit", target});
    dirty({"hotkeys", "video"});
  }

  void showStorage()
  {
    const policy::StorageStatus& status = services().storage().status();
    storage_.clear();
    if (status.limitBytes > 0 && status.reason != "disabled")
      storage_.push_back({"Clips", bytesShort(status.managedBytes) + " of " + bytesShort(status.limitBytes)});
    else
      storage_.push_back({"Clips", bytesShort(status.managedBytes)});
    storage_.push_back({"Kept separately", bytesShort(status.keptBytes)});
    storageState_ = status.reason;
    storageNotice_ = storageError_.empty() ? settings::storageNotice(status, false) : storageError_;
    canClean_ = status.reason == "needs-review";
    dirty({"storage", "storage_state", "storage_notice", "can_clean", "cleaning"});
  }

  // --- fitting -----------------------------------------------------------------

  // Before every frame: as many clips as the window has room for.
  bool fit()
  {
    Rml::Element* page = root();
    Rml::Element* recent = page ? find("#recent") : nullptr;
    Rml::Element* buffer = page ? find("#buffer") : nullptr;
    if (!recent || !buffer)
      return false;
    const float scale = runtime().scale();
    bool again = false;
    const float track = buffer->GetClientWidth() / scale;
    if (track > 0 && std::abs(track - pageWidth_) > 0.5f) {
      pageWidth_ = track;
      thinMarks();
      placeLabel();
      dirty({"marks"});
      again = true;
    }
    const float width = recent->GetClientWidth() / scale;
    Rml::Element* area = find(".page-scroll");
    const float scroll = area->GetScrollTop();
    const float top = (recent->GetAbsoluteTop() + scroll - page->GetAbsoluteTop()) / scale + 40;
    const float height = page->GetClientHeight() / scale;
    // Rows that reach into the padding at the end of the page bring the scroll
    // bar. It makes the clips narrower and so lower, they fit without it, and
    // the page would switch between both forever.
    const float below = area->GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Bottom) / scale + 4;
    if (width <= 0)
      return again;
    const int columns = clipColumns(width);
    const int rows = std::max(2, static_cast<int>((height - top - below) / clipRowHeight(width, columns)));
    if (columns != columns_ || rows != rows_ || std::abs(width - gridWidth_) > 0.5f) {
      gridWidth_ = width;
      columns_ = columns;
      rows_ = rows;
      char text[32];
      std::snprintf(text, sizeof text, "%.1fdp", clipCardWidth(width, columns));
      cardWidth_ = text;
      std::snprintf(text, sizeof text, "%.1fdp", clipPictureHeight(width, columns));
      thumbHeight_ = text;
      dirty({"card_width", "thumb_height"});
      showClips();
      again = true;
    }
    return again;
  }

  void dirty(std::initializer_list<const char*> names)
  {
    if (handle_)
      for (const char* name : names)
        handle_.DirtyVariable(name);
  }

  Rml::DataModelHandle handle_;
  runtime::TimerId recordClock_ = 0;
  std::shared_ptr<int> alive_ = std::make_shared<int>(); // another one after unmounted()
  double clipSeconds_ = 60;
  float pageWidth_ = 0, gridWidth_ = 0;
  int columns_ = 4, rows_ = 2;

  Rml::String name_, detail_, icon_, kind_, hint_, hintDetail_, hintCause_, recordTime_, clipLabel_, clipSize_, idleText_, emptyText_, cardWidth_ = "234dp", thumbHeight_ = "140dp";
  Rml::String storageState_, storageNotice_, storageError_;
  bool canClean_ = false, cleaning_ = false;
  bool recording_ = false, saving_ = false, canSave_ = false, canRecord_ = false, buffering_ = false, labelOutside_ = false;
  float filled_ = 0, clipWidth_ = 0, labelRight_ = 0;
  std::vector<Preset> presets_;
  std::vector<Mark> marks_;
  std::vector<Loss> losses_;
  std::vector<Notice> notices_;
  std::vector<Card> cards_;
  std::vector<Shortcut> shortcuts_;
  std::vector<Fact> video_, storage_;
};

} // namespace

void registerCapturePage(Runtime& runtime)
{
  runtime.addStyle("rcss/capture.rcss");
  runtime.router().add("capture", [] { return std::make_unique<CapturePage>(); });
}

} // namespace shard::ui::app
