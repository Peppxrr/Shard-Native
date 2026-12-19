// The Editor page: one clip with its preview, the inspector and the timeline.
// docs/UI-DESIGN.md "Editor". Opened as "editor" with the clip id in "clip";
// without one it opens the newest clip, which is what screenshots use.
#include "app/app.h"
#include "app/pages/pages.h"
#include "editor/clip_export.h"
#include "editor/clip_media.h"
#include "editor/controls.h"
#include "editor/editor_media.h"
#include "editor/model.h"
#include "editor/timeline_element.h"
#include "editor/timeline_scale.h"
#include "runtime/runtime.h"
#include "runtime/tasks.h"
#include "services/library_query.h"
#include "services/text.h"
#include "widgets/control.h"
#include "widgets/menu.h"
#include "widgets/player.h"
#include "widgets/toast.h"

#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <cmath>
#include <set>

namespace shard::ui::editor {

namespace {

using app::recall;
using app::remember;
using services::Result;

// Sizes in dp, from docs/UI-DESIGN.md.
constexpr float kInspectorWidth = 304, kInspectorLeast = 260, kInspectorMost = 420;
constexpr float kTimelineLeast = 160, kTimelineShare = 0.6f;
constexpr float kResizeStep = 24;
constexpr float kTwoColumns = 2400;
constexpr float kToolsHeight = 40;

constexpr double kZoomStep = 1.4;
constexpr double kSeekStep = 5;
constexpr double kStillsDelay = 0.12;
constexpr size_t kMostDrafts = 20;

constexpr const char* kDrafts = "editor.drafts";
constexpr runtime::TimerId kAsking = ~runtime::TimerId(0);

struct LaneLabel {
  Rml::String name, more;
  int track = kVideo;
  int colour = 0; // 1 to 6, 0 for none
  float top = 0, height = 0; // pixels
  bool quiet = false;
};
struct TrackRow {
  Rml::String name;
  int stream = 0;
  int colour = 0;
  bool muted = false, included = true;
  double volume = 1;
  int percent = 100;
};
struct Shortcut {
  Rml::String label;
  std::vector<Rml::String> keys; // written as for shard-keys
};

const std::vector<Shortcut>& shortcuts()
{
  static const std::vector<Shortcut> list = {
      {"Play or pause", {"Space"}},
      {"Split linked clips", {"S"}},
      {"Split the selected clip", {"Alt+S"}},
      {"Delete the selected clip", {"Del"}},
      {"Move one clip, no snapping", {"Alt+Drag"}},
      {"Undo", {"Ctrl+Z"}},
      {"Redo", {"Ctrl+Y"}},
      {"Back or forward 5 seconds", {"Left", "Right"}},
      {"One frame", {"Shift+Left", "Right"}},
      {"Zoom the timeline", {"Ctrl+Scroll"}},
  };
  return list;
}

// Edits are compared without the selection and the edit counter.
bool sameEdit(State a, State b)
{
  a.selection.reset();
  b.selection.reset();
  a.revision = b.revision = 0;
  return a == b;
}

int keyOf(const Rml::Event& event) { return event.GetParameter("key_identifier", 0); }

class EditorPage final : public View {
public:
  std::string source() const override { return "rml/editor.rml"; }

  void bind() override
  {
    auto data = model("editor");
    if (auto s = data.RegisterStruct<LaneLabel>()) {
      s.RegisterMember("name", &LaneLabel::name);
      s.RegisterMember("more", &LaneLabel::more);
      s.RegisterMember("track", &LaneLabel::track);
      s.RegisterMember("colour", &LaneLabel::colour);
      s.RegisterMember("top", &LaneLabel::top);
      s.RegisterMember("height", &LaneLabel::height);
      s.RegisterMember("quiet", &LaneLabel::quiet);
    }
    if (auto s = data.RegisterStruct<TrackRow>()) {
      s.RegisterMember("name", &TrackRow::name);
      s.RegisterMember("stream", &TrackRow::stream);
      s.RegisterMember("colour", &TrackRow::colour);
      s.RegisterMember("muted", &TrackRow::muted);
      s.RegisterMember("included", &TrackRow::included);
      s.RegisterMember("volume", &TrackRow::volume);
      s.RegisterMember("percent", &TrackRow::percent);
    }
    data.RegisterArray<std::vector<Rml::String>>();
    if (auto s = data.RegisterStruct<Shortcut>()) {
      s.RegisterMember("label", &Shortcut::label);
      s.RegisterMember("keys", &Shortcut::keys);
    }
    data.RegisterArray<std::vector<LaneLabel>>();
    data.RegisterArray<std::vector<TrackRow>>();
    data.RegisterArray<std::vector<Shortcut>>();

    data.Bind("name", &v_.name);
    data.Bind("file_name", &v_.fileName);
    data.Bind("can_rename", &v_.canRename);
    data.Bind("renaming", &v_.renaming);
    data.Bind("rename_text", &v_.renameText);
    data.Bind("exporting", &v_.exporting);
    data.Bind("export_phase", &v_.exportPhase);
    data.Bind("export_percent", &v_.exportPercent);
    data.Bind("can_reset", &v_.canReset);
    data.Bind("can_export", &v_.canExport);
    data.Bind("pane_open", &v_.paneOpen);
    data.Bind("status", &v_.status);
    data.Bind("theatre", &v_.theatre);
    data.Bind("tab", &v_.tab);
    data.Bind("export_length", &v_.exportLength);
    data.Bind("export_resolution", &v_.exportResolution);
    data.Bind("export_fps", &v_.exportFps);
    data.Bind("export_limit", &v_.exportLimit);
    data.Bind("export_estimate", &v_.exportEstimate);
    data.Bind("tracks", &v_.tracks);
    data.Bind("audio_empty", &v_.audioEmpty);
    data.Bind("has_selection", &v_.hasSelection);
    data.Bind("sel_track", &v_.selTrack);
    data.Bind("sel_start", &v_.selStart);
    data.Bind("sel_end", &v_.selEnd);
    data.Bind("sel_length", &v_.selLength);
    data.Bind("shortcuts", &v_.shortcuts);
    data.Bind("can_undo", &v_.canUndo);
    data.Bind("can_redo", &v_.canRedo);
    data.Bind("can_split", &v_.canSplit);
    data.Bind("can_trim", &v_.canTrim);
    data.Bind("has_audio", &v_.hasAudio);
    data.Bind("linked", &v_.linked);
    data.Bind("snapping", &v_.snapping);
    data.Bind("zoom_text", &v_.zoomText);
    data.Bind("can_zoom_in", &v_.canZoomIn);
    data.Bind("can_zoom_out", &v_.canZoomOut);
    data.Bind("lanes", &v_.lanes);
    data.Bind("tracks_open", &v_.tracksOpen);
    data.Bind("tip", &v_.tip);
    data.Bind("tip_x", &v_.tipX);
    data.Bind("tip_y", &v_.tipY);

    auto action = [&](const char* name, std::function<void(const Rml::VariantList&)> run) {
      data.BindEventCallback(name, [run = std::move(run)](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { run(a); });
    };
    auto number = [](const Rml::VariantList& a, size_t i) { return i < a.size() ? a[i].Get<double>() : 0.0; };
    auto boolean = [](const Rml::VariantList& a, size_t i) { return i < a.size() && a[i].Get<bool>(); };
    action("library", [this](const auto&) { leave(); });
    action("rename", [this](const auto&) { startRename(); });
    action("rename_done", [this](const auto&) { finishRename(true); });
    action("reset", [this](const auto&) { reset(); });
    action("export", [this](const auto&) { startExport(); });
    action("cancel_export", [this](const auto&) { export_->cancel(); });
    action("toggle_pane", [this](const auto&) {
      v_.paneOpen = !v_.paneOpen;
      dirty();
    });
    action("show_tab", [this](const auto& a) {
      v_.tab = a.empty() ? "export" : a[0].template Get<Rml::String>();
      remember("editor.tab", v_.tab);
      dirty();
    });
    action("mute", [this, number](const auto& a) {
      if (const AudioTrack* track = findAudio(present(), static_cast<int>(number(a, 0))))
        changeTrack(track->info.streamIndex, {.muted = !track->muted});
    });
    action("include", [this, number](const auto& a) {
      if (const AudioTrack* track = findAudio(present(), static_cast<int>(number(a, 0))))
        changeTrack(track->info.streamIndex, {.included = !track->included});
    });
    action("volume", [this, number](const auto& a) {
      changeTrack(static_cast<int>(number(a, 0)), {.volume = std::round(number(a, 1) * 100) / 100}, true);
    });
    action("volume_done", [this](const auto&) { sliding_.reset(); });
    action("set_start", [this, number](const auto& a) { setEdge(Edge::Start, number(a, 0)); });
    action("set_end", [this, number](const auto& a) { setEdge(Edge::End, number(a, 0)); });
    action("undo", [this](const auto&) { undo(); });
    action("redo", [this](const auto&) { redo(); });
    action("split", [this, boolean](const auto& a) { split(boolean(a, 0)); });
    action("delete", [this](const auto&) { deleteSelected(); });
    action("trim", [this, boolean](const auto& a) { trimToPlayhead(boolean(a, 0)); });
    action("link", [this](const auto&) { toggleLink(); });
    action("toggle_tracks", [this](const auto&) { toggleTracks(); });
    action("snap", [this](const auto&) {
      v_.snapping = !v_.snapping;
      remember("editor.snapping", v_.snapping);
      if (timeline_)
        timeline_->control().setSnapping(v_.snapping);
      dirty();
    });
    action("zoom_in", [this](const auto&) { zoomBy(kZoomStep); });
    action("zoom_out", [this](const auto&) { zoomBy(1 / kZoomStep); });
    action("zoom_fit", [this](const auto&) { zoomBy(0); });
    handle_ = data.GetModelHandle();

    v_.snapping = recall("editor.snapping", true);
    v_.tab = recall<std::string>("editor.tab", "export");
    if (v_.tab != "export" && v_.tab != "audio" && v_.tab != "selection")
      v_.tab = "export";
    v_.shortcuts = shortcuts();
    inspectorWidth_ = std::clamp(recall("editor.inspector-width", kInspectorWidth), kInspectorLeast, kInspectorMost);
    for (const bool open : {false, true})
      timelineHeights_[open] = recall(heightKey(open), 0.f);

    keep(app::services().library().changed.subscribe([this] { libraryChanged(); }));
    keep(runtime().onFrame([this] { return frame(); }));
    export_ = newExport();
  }

  void mounted() override
  {
    timeline_ = dynamic_cast<TimelineElement*>(find("#timeline"));
    player_ = PlayerElement::from(find("#player"));
    root_ = find("#editor");
    if (timeline_) {
      TimelineControl& control = timeline_->control();
      control.setSnapping(v_.snapping);
      control.setAudioCollapsed(recall("editor.audio-collapsed", true));
      control.onScrub = [this](double time) { seek(time); };
      control.onScrubEnd = [this](double time) { seek(time); };
      control.onSelect = [this](const Selection& selection) {
        history_.select(selection);
        applyState();
      };
      control.onCommit = [this](State next) { commit(std::move(next)); };
      timeline_->onStillsWanted = [this](const std::vector<double>& times) { stillsWanted(times); };
      timeline_->onMenu = [this](const Hit& hit, Rml::Vector2f at) { timelineMenu(hit, at); };
      timeline_->onDroppedFrames = [this](int segment) { showDroppedFrames(segment); };
    }

    on(root_, "mousemove", [this](Rml::Event& e) {
      pointer_ = {e.GetParameter("mouse_x", 0.f), e.GetParameter("mouse_y", 0.f)};
    });
    player_->actions.toggle = [this] { togglePlay(); };
    player_->actions.seek = [this](double part) {
      const TimeRange range = exportRange(present());
      seek(range.start + part * range.duration());
    };
    player_->actions.fullscreen = [this](bool on) {
      v_.theatre = on;
      dirty();
    };
    connectSound(*player_, [this] { return media_.get(); });
    on(player_, "contextmenu", [this](Rml::Event& e) {
      openContextMenu(e, {{.label = "Copy playback report", .disabled = !loaded_, .action = [this] { copyPlaybackReport(clip_, *media_); }}});
    });
    on("#labels", "contextmenu", [this](Rml::Event& e) { labelMenu(e); });
    on("#editor-title", "dblclick", [this](Rml::Event&) { startRename(); });
    on("#rename", "keydown", [this](Rml::Event& e) {
      if (keyOf(e) == Rml::Input::KI_RETURN || keyOf(e) == Rml::Input::KI_NUMPADENTER)
        finishRename(true);
    });
    addShortcuts();

    Rml::Element* sideSplit = find("#inspector-split");
    on(sideSplit, "drag", [this](Rml::Event& e) {
      const float right = root_->GetAbsoluteLeft() + root_->GetClientWidth();
      inspectorWidth_ = std::clamp((right - e.GetParameter("mouse_x", 0.f)) / scale() / columns(), kInspectorLeast, kInspectorMost);
    });
    on(sideSplit, "dragend", [this](Rml::Event&) { remember("editor.inspector-width", inspectorWidth_); });
    on(sideSplit, "dblclick", [this](Rml::Event&) {
      inspectorWidth_ = kInspectorWidth;
      remember("editor.inspector-width", inspectorWidth_);
    });
    on(sideSplit, "keydown", [this](Rml::Event& e) {
      const int k = keyOf(e);
      if (k != Rml::Input::KI_LEFT && k != Rml::Input::KI_RIGHT)
        return;
      inspectorWidth_ = std::clamp(inspectorWidth_ + (k == Rml::Input::KI_LEFT ? kResizeStep : -kResizeStep), kInspectorLeast, kInspectorMost);
      remember("editor.inspector-width", inspectorWidth_);
      e.StopPropagation();
    });

    Rml::Element* timelineSplit = find("#timeline-split");
    on(timelineSplit, "drag", [this](Rml::Event& e) {
      Rml::Element* body = find("#editor-body");
      const float bottom = body->GetAbsoluteTop() + body->GetClientHeight();
      timelineHeight() = std::max(kTimelineLeast, (bottom - e.GetParameter("mouse_y", 0.f)) / scale());
    });
    on(timelineSplit, "dragend", [this](Rml::Event&) { rememberHeight(); });
    on(timelineSplit, "dblclick", [this](Rml::Event&) {
      timelineHeight() = 0;
      rememberHeight();
    });
    on(timelineSplit, "keydown", [this](Rml::Event& e) {
      const int k = keyOf(e);
      if (k != Rml::Input::KI_UP && k != Rml::Input::KI_DOWN)
        return;
      timelineHeight() = std::max(kTimelineLeast, shownTimeline_ + (k == Rml::Input::KI_UP ? kResizeStep : -kResizeStep));
      rememberHeight();
      e.StopPropagation();
    });

    open();
  }

  void unmounted() override
  {
    close();
    keepExporting(std::move(export_));
  }

  // Another clip was chosen, for example in a notification.
  void paramsChanged() override
  {
    if (param("clip") == clip_.id)
      return;
    if (v_.exporting) {
      keepExporting(std::move(export_));
      export_ = newExport();
      showExport();
    }
    close();
    open();
  }

  // An export goes on without the page. Quitting would end it.
  bool mayLeave(Leaving why, std::function<void()> leave) override
  {
    return why == Leaving::Page || export_->mayLeave(why, std::move(leave));
  }
  bool mayUnload() override { return false; } // someone is in the middle of an edit

private:
  // What the RML shows.
  struct Shown {
    Rml::String name, fileName, renameText, exportPhase, tab = "export";
    Rml::String exportLength, exportResolution, exportFps, exportLimit, exportEstimate, audioEmpty;
    Rml::String selTrack, selStart, selEnd, selLength, zoomText = "100%";
    Rml::String tip, status;
    bool canRename = false, renaming = false, exporting = false, canReset = false, canExport = false, paneOpen = false;
    bool theatre = false, hasSelection = false;
    bool canUndo = false, canRedo = false, canSplit = false, canTrim = false, hasAudio = false, linked = true, tracksOpen = false;
    bool snapping = true, canZoomIn = false, canZoomOut = false;
    float exportPercent = 0, tipX = 0, tipY = 0;
    std::vector<TrackRow> tracks;
    std::vector<Shortcut> shortcuts;
    std::vector<LaneLabel> lanes;
  };
  struct StillJob {
    services::CancelToken token;
    std::set<double> left;
  };

  float scale() const { return runtime().scale(); }
  float columns() const { return twoColumns_ ? 2.f : 1.f; }
  const State& present() const { return history_.present(); }
  void dirty() { handle_.DirtyAllVariables(); }

  // --- opening and closing ---------------------------------------------------

  void open()
  {
    alive_ = std::make_shared<bool>(true);
    const auto& clips = app::services().library().clips();
    const std::string wanted = param("clip");
    const auto it = std::find_if(clips.begin(), clips.end(), [&](const contract::ClipRecord& c) { return wanted.empty() || c.id == wanted; });
    if (it == clips.end()) {
      waitingForLibrary_ = !app::services().library().loaded();
      showFailure(waitingForLibrary_ ? "Loading the library" : "This clip is no longer in the library.");
      return;
    }
    waitingForLibrary_ = false;
    clip_ = *it;
    v_.fileName = services::clipFileName(clip_);
    v_.name = services::fromPath(services::toPath(clip_.path).stem());
    v_.status = "Loading preview";
    player_->setState(PlayerElement::State::Loading, v_.status);
    player_->setPoster(clip_.thumb);
    media_ = createClipMedia(runtime(), clip_);
    applySound(*player_, *media_);
    player_->setSurface(&media_->surface());
    media_->open(clip_.path);
    if (timeline_)
      timeline_->setDroppedFrames(clip_.lag ? clip_.lag->segments : std::vector<contract::ClipLagSegment>{});

    const auto alive = alive_;
    app::services().library().audioTracks(clip_.id, [this, alive](Result<std::vector<contract::AudioTrackInfo>> result) {
      if (!*alive)
        return;
      if (result)
        tracks_ = result.value();
      tracksKnown_ = true;
      runtime().requestFrame();
    });
    dirty();
  }

  void close()
  {
    if (alive_)
      *alive_ = false;
    for (auto& token : waveTokens_)
      token.cancel();
    waveTokens_.clear();
    for (StillJob& job : stillJobs_)
      job.token.cancel();
    stillJobs_.clear();
    pendingStills_.clear();
    if (stillTimer_ && stillTimer_ != kAsking)
      runtime::cancelTimer(stillTimer_);
    stillTimer_ = 0;
    if (player_) {
      player_->setFullscreen(false);
      player_->setSurface(nullptr);
      player_->setPlaying(false);
    }
    media_.reset();
    loaded_ = tracksKnown_ = failed_ = playing_ = false;
    v_.renaming = false;
    v_.canExport = v_.canRename = v_.canReset = v_.canUndo = v_.canRedo = v_.canSplit = v_.canTrim = v_.hasSelection = false;
    time_ = 0;
    tracks_.clear();
    peaks_.clear();
    history_ = History();
    if (timeline_) {
      timeline_->setPeaks({});
      timeline_->clearStills();
    }
  }

  void libraryChanged()
  {
    if (waitingForLibrary_ && app::services().library().loaded())
      open();
  }

  void showFailure(const std::string& text)
  {
    failed_ = true;
    v_.status = text;
    player_->setState(PlayerElement::State::Error, text);
    v_.canExport = v_.canRename = false;
    dirty();
  }

  // Once the file is open and the audio tracks are known.
  void start()
  {
    const media::MediaInfo info = media_->info();
    duration_ = info.durationSec > 0 ? info.durationSec : clip_.durationMs / 1000;
    if (!tracks_.size() && !info.audio.empty())
      for (const media::AudioStreamDesc& stream : info.audio)
        tracks_.push_back({stream.streamIndex, stream.audioIndex, stream.codec,
                           stream.name.empty() ? "Track " + std::to_string(stream.audioIndex + 1) : stream.name,
                           "unknown", stream.channels, stream.sampleRate, 0});
    State state = createState(duration_, tracks_);
    original_ = state;
    if (const auto draft = loadDraft())
      state = *draft;
    history_ = History(state);
    loaded_ = true;
    v_.status.clear();
    player_->setState(PlayerElement::State::Ready);
    v_.canRename = true;
    v_.audioEmpty = "This clip has no audio. Exports are video only.";
    plan_ = {};
    if (timeline_) {
      timeline_->control().setPlayhead(0);
      timeline_->control().zoomTo(1);
    }
    applyState();
    requestWaveforms();
  }

  std::optional<State> loadDraft() const
  {
    const nlohmann::json drafts = recall<nlohmann::json>(kDrafts, nlohmann::json::array());
    if (!drafts.is_array())
      return std::nullopt;
    for (const nlohmann::json& draft : drafts)
      if (draft.is_object() && draft.value("clip", "") == clip_.id && draft.contains("edit"))
        return stateFromJson(draft["edit"], duration_, tracks_);
    return std::nullopt;
  }

  // The edit is kept until the clip opens again, so leaving loses nothing.
  void saveDraft()
  {
    nlohmann::json drafts = recall<nlohmann::json>(kDrafts, nlohmann::json::array());
    if (!drafts.is_array())
      drafts = nlohmann::json::array();
    nlohmann::json kept = nlohmann::json::array();
    if (!sameEdit(present(), original_))
      kept.push_back({{"clip", clip_.id}, {"edit", toJson(present())}});
    for (const nlohmann::json& draft : drafts)
      if (draft.is_object() && draft.value("clip", "") != clip_.id && kept.size() < kMostDrafts)
        kept.push_back(draft);
    remember(kDrafts, std::move(kept));
  }

  void leave()
  {
    if (v_.exporting)
      return;
    runtime().router().go("library", {{"clip", clip_.id}});
  }

  // --- every frame -----------------------------------------------------------

  bool frame()
  {
    if (!media_ || !root_)
      return false;
    const double now = runtime::now();
    const double elapsed = lastFrame_ > 0 ? std::min(0.1, now - lastFrame_) : 0;
    lastFrame_ = now;
    bool more = media_->update();

    if (!loaded_) {
      if (media_->state() == EditorMedia::State::Failed && !failed_)
        showFailure(media_->error().empty() ? "The clip cannot be played." : media_->error());
      else if (media_->state() == EditorMedia::State::Ready && tracksKnown_)
        start();
    }
    if (loaded_) {
      const bool playing = media_->playing();
      if (playing || playing != playing_) {
        time_ = media_->position();
        if (timeline_)
          timeline_->control().setPlayhead(time_, playing);
        playing_ = playing;
        player_->setPlaying(playing);
        showTime();
        showTools();
      }
      more = more || playing;
    }
    if (timeline_ && timeline_->tick(elapsed))
      more = true;
    layout();
    if (focusRename_)
      if (auto* input = dynamic_cast<Rml::ElementFormControlInput*>(find("#rename"))) {
        focusRename_ = false;
        input->Focus();
        input->Select();
      }
    return more;
  }

  // Sizes that depend on the window, the saved pane sizes and the lanes.
  void layout()
  {
    const float width = root_->GetClientWidth() / scale();
    if (width <= 0)
      return;
    twoColumns_ = width >= kTwoColumns;
    dom::attribute(root_, "data-columns", twoColumns_ ? "2" : "1");
    dom::attribute(root_, "data-pane", v_.paneOpen ? "open" : "closed");

    const float inspectorWidth = std::round(inspectorWidth_ * columns());
    if (inspectorWidth != shownInspector_) {
      shownInspector_ = inspectorWidth;
      find("#inspector")->SetProperty(Rml::PropertyId::Width, Rml::Property(inspectorWidth, Rml::Unit::DP));
    }

    // The timeline is as tall as its lanes until the user drags the divider,
    // and leaves the preview at least 40 % of the room.
    Rml::Element* body = find("#editor-body");
    Rml::Element* pane = find("#timeline-pane");
    if (body && pane && timeline_) {
      const TimelineControl& control = timeline_->control();
      const float natural = kToolsHeight + static_cast<float>(control.naturalHeight() / control.metrics().scale) + 2;
      const float chosen = timelineHeight();
      const float room = body->GetClientHeight() / scale();
      const float most = std::max(kTimelineLeast, room * kTimelineShare);
      dom::attribute(body, "data-timeline-size", chosen > 0 ? "custom" : "auto");
      const float wanted = chosen > 0 ? chosen : natural;
      const float shown = std::round(std::clamp(wanted, kTimelineLeast, most));
      if (shown != shownTimeline_) {
        shownTimeline_ = shown;
        pane->SetProperty(Rml::PropertyId::Height, Rml::Property(shown, Rml::Unit::DP));
      }
      // Themes may read the height that was chosen with the divider.
      const char* variable = "--editor-timeline-h";
      const std::string value = chosen > 0 ? std::to_string(static_cast<int>(shown)) + "dp" : "";
      const Rml::Property* set = body->GetLocalProperty(variable);
      if (value.empty() && set)
        body->RemoveProperty(variable);
      else if (!value.empty() && (!set || set->Get<Rml::String>() != value))
        body->SetProperty(variable, value);
    }

    if (timeline_ && timeline_->control().version() != shownVersion_) {
      shownVersion_ = timeline_->control().version();
      showLanes();
      showZoom();
    }
  }

  // --- the edit --------------------------------------------------------------

  void commit(State next)
  {
    if (!loaded_ || !history_.commit(std::move(next)))
      return;
    sliding_.reset();
    applyState();
  }

  void undo()
  {
    if (loaded_ && history_.undo())
      applyState();
  }
  void redo()
  {
    if (loaded_ && history_.redo())
      applyState();
  }

  // One drag of a slider is one step in the history.
  void changeTrack(Track track, TrackChange change, bool slider = false)
  {
    if (!loaded_)
      return;
    State next = updateAudioTrack(present(), track, change);
    if (sameEdit(next, present()))
      return;
    if (slider && sliding_ == track)
      history_.amend(std::move(next));
    else
      history_.commit(std::move(next));
    sliding_ = slider ? std::optional<Track>(track) : std::nullopt;
    applyState();
  }

  void reset() { commit(resetState(present(), tracks_)); }
  void toggleLink()
  {
    const bool separate = present().audioLinked;
    // Separate tracks are there to be edited, so they get their rows.
    showTracks(separate);
    commit(separate ? separateAudio(present()) : linkAudio(present()));
  }

  // A row for each audio track, or their sum in the video clips.
  void showTracks(bool open)
  {
    if (!timeline_ || !loaded_)
      return;
    timeline_->control().setAudioCollapsed(!open);
    applyState();
  }
  void toggleTracks()
  {
    const bool open = timeline_ && timeline_->control().audioCollapsed();
    showTracks(open);
    remember("editor.audio-collapsed", !open);
  }

  static const char* heightKey(bool tracksOpen) { return tracksOpen ? "editor.timeline-height" : "editor.timeline-height-collapsed"; }
  // With and without rows for the audio it has a height of its own.
  float& timelineHeight() { return timelineHeights_[!timeline_->control().audioCollapsed()]; }
  void rememberHeight() { remember(heightKey(!timeline_->control().audioCollapsed()), timelineHeight()); }
  void split(bool selectedOnly) { commit(splitLinkedClips(present(), time_, selectedOnly)); }

  void deleteSelected()
  {
    if (const auto& selection = present().selection)
      commit(deleteClip(present(), selection->track, selection->clip));
  }

  void trimToPlayhead(bool videoOnly)
  {
    if (const auto& selection = present().selection)
      commit(trimClipToPlayhead(present(), selection->track, selection->clip, time_, videoOnly));
  }

  // A start or end typed into the inspector, as far as the edit allows it.
  void setEdge(Edge edge, double seconds)
  {
    const auto& selection = present().selection;
    const std::vector<Clip> clips = selection ? trackClips(present(), selection->track) : std::vector<Clip>{};
    if (const Clip* clip = selection ? findClip(clips, selection->clip) : nullptr) {
      const double now = edge == Edge::Start ? clip->timelineStart : clip->end();
      if (std::abs(seconds - now) >= 0.0005) // the field shows milliseconds
        commit(trimClip(present(), selection->track, selection->clip, edge, seconds));
    }
    showSelection(); // the field goes back to what the clip has now
    dirty();
  }

  void applyState()
  {
    // What is selected has to be visible.
    if (const auto& selection = present().selection;
        timeline_ && timeline_->control().audioCollapsed() && selection && selection->track != kVideo)
      history_.select(std::nullopt);
    const State& state = present();
    if (timeline_)
      timeline_->control().setState(state);
    media::TimelinePlan plan = toPlan(state);
    if (plan != plan_) {
      plan_ = std::move(plan);
      media_->setPlan(plan_);
      // A shorter edit can end before the playhead.
      const TimeRange range = exportRange(state);
      if (time_ > range.end)
        seek(range.end);
    }
    if (timeline_) {
      PeakMap shown;
      for (const auto& [stream, peaks] : peaks_)
        if (findAudio(state, stream))
          shown[stream] = peaks;
      if (shown.size() != shownPeaks_) {
        shownPeaks_ = shown.size();
        timeline_->setPeaks(std::move(shown));
      }
    }
    saveDraft();
    showEdit();
  }

  // --- showing ---------------------------------------------------------------

  void showEdit()
  {
    const State& state = present();
    const TimeRange range = exportRange(state);
    const contract::Settings& settings = app::services().settings().get();
    const contract::ExportSettings& out = settings.exportSettings;

    v_.canReset = loaded_ && !sameEdit(state, original_);
    v_.canExport = loaded_ && range.duration() > 0;
    v_.canUndo = history_.canUndo();
    v_.canRedo = history_.canRedo();
    v_.hasAudio = !state.audio.empty();
    v_.linked = state.audioLinked;
    showAudioLayout();

    v_.exportLength = formatClock(range.duration(), true);
    const int width = clip_.width.value_or(0), height = clip_.height.value_or(0);
    // Exports scale down to the setting, never up.
    int outHeight = height;
    for (const int lines : {1080, 720, 480, 360})
      if (out.resolution == std::to_string(lines) + "p" && lines < height)
        outHeight = lines;
    const int outWidth = height > 0 ? static_cast<int>(std::lround(width * double(outHeight) / height / 2)) * 2 : 0;
    v_.exportResolution = outWidth > 0 ? std::to_string(outWidth) + " \xc3\x97 " + std::to_string(outHeight) : "Same as the clip";
    v_.exportFps = clip_.fps ? std::to_string(static_cast<int>(std::lround(*clip_.fps))) + " fps" : "";
    v_.exportLimit = out.targetMb > 0 ? numberText(out.targetMb, 1) + " MB" : "None";
    const double estimate = clip_.sizeBytes > 0 ? estimateExportBytes(state, clip_.sizeBytes, out.targetMb) : 0;
    v_.exportEstimate = estimate > 0 ? "About " + services::formatClipSize(estimate) : "";

    v_.tracks.clear();
    for (const AudioTrack& track : state.audio) {
      TrackRow row;
      row.name = track.info.name;
      row.stream = track.info.streamIndex;
      row.colour = colourSlot(track.info) + 1;
      row.muted = track.muted;
      row.included = track.included;
      row.volume = track.volume;
      row.percent = static_cast<int>(std::lround(track.volume * 100));
      v_.tracks.push_back(std::move(row));
    }

    showTools();
    showSelection();
    showTime();
    showLanes();
    showZoom();
    dirty();
  }

  // For themes: docs/THEME-API.md.
  void showAudioLayout()
  {
    Rml::Element* pane = find("#timeline-pane");
    if (!pane || !timeline_)
      return;
    const State& state = present();
    pane->SetAttribute("data-audio", state.audio.empty() ? "none" : state.audioLinked ? "linked" : "separate");
    v_.tracksOpen = !timeline_->control().audioCollapsed();
    if (state.audio.empty())
      pane->RemoveAttribute("data-audio-view");
    else
      pane->SetAttribute("data-audio-view", v_.tracksOpen ? "expanded" : "collapsed");
  }

  // What the playhead decides: whether there is something to split or trim.
  void showTools()
  {
    const State& state = present();
    const auto& selection = state.selection;
    const std::vector<Clip> clips = selection ? trackClips(state, selection->track) : std::vector<Clip>{};
    const Clip* clip = selection ? findClip(clips, selection->clip) : nullptr;
    const bool canTrim = clip && time_ > clip->timelineStart && time_ < clip->end();
    bool canSplit = loaded_ && clipAt(trackClips(state, kVideo), time_) != nullptr;
    for (const AudioTrack& track : state.audio)
      canSplit = canSplit || (loaded_ && clipAt(trackClips(state, track.info.streamIndex), time_) != nullptr);
    if (canTrim != v_.canTrim || canSplit != v_.canSplit) {
      v_.canTrim = canTrim;
      v_.canSplit = canSplit;
      handle_.DirtyVariable("can_trim");
      handle_.DirtyVariable("can_split");
    }
  }

  void showSelection()
  {
    const auto& selection = present().selection;
    const Clip* clip = nullptr;
    std::vector<Clip> clips;
    if (selection) {
      clips = trackClips(present(), selection->track);
      clip = findClip(clips, selection->clip);
    }
    v_.hasSelection = clip != nullptr;
    if (!clip)
      return;
    const AudioTrack* track = findAudio(present(), selection->track);
    const size_t index = static_cast<size_t>(clip - clips.data());
    v_.selTrack = (track ? track->info.name : std::string("Video")) + ", clip " + std::to_string(index + 1) + " of " +
                  std::to_string(clips.size());
    v_.selStart = numberText(clip->timelineStart);
    v_.selEnd = numberText(clip->end());
    v_.selLength = formatClock(clip->length(), true);
  }

  void showTime()
  {
    const TimeRange range = exportRange(present());
    const double done = std::clamp(time_ - range.start, 0.0, std::max(0.0, range.duration()));
    player_->setTime(range.duration() > 0 ? done / range.duration() : 0, formatClock(done, true), formatClock(range.duration(), true));
  }

  void showLanes()
  {
    if (!timeline_)
      return;
    const TimelineControl& control = timeline_->control();
    std::vector<LaneLabel> lanes;
    for (const Lane& lane : control.lanes()) {
      LaneLabel label;
      label.track = lane.track;
      label.top = static_cast<float>(control.metrics().ruler + lane.top - control.scrollY());
      label.height = static_cast<float>(lane.height);
      if (const AudioTrack* track = findAudio(present(), lane.track)) {
        label.name = track->info.name;
        label.colour = colourSlot(track->info) + 1;
        label.quiet = track->muted || !track->included;
      } else {
        label.name = "Video";
        if (const size_t count = present().audio.size(); lane.mix)
          label.more = count == 1 ? "1 audio track" : std::to_string(count) + " audio tracks";
      }
      lanes.push_back(std::move(label));
    }
    const bool same = lanes.size() == v_.lanes.size() &&
                      std::equal(lanes.begin(), lanes.end(), v_.lanes.begin(), [](const LaneLabel& a, const LaneLabel& b) {
                        return a.name == b.name && a.more == b.more && a.top == b.top && a.height == b.height && a.colour == b.colour && a.quiet == b.quiet;
                      });
    if (!same) {
      v_.lanes = std::move(lanes);
      handle_.DirtyVariable("lanes");
    }
  }

  void showZoom()
  {
    if (!timeline_)
      return;
    const TimelineControl& control = timeline_->control();
    const Rml::String text = std::to_string(static_cast<long long>(std::lround(control.zoom() * 100))) + "%";
    const bool in = control.zoom() < control.largestZoom() - 1e-6, out = control.zoom() > 1 + 1e-6;
    if (text != v_.zoomText || in != v_.canZoomIn || out != v_.canZoomOut) {
      v_.zoomText = text;
      v_.canZoomIn = in;
      v_.canZoomOut = out;
      for (const char* name : {"zoom_text", "can_zoom_in", "can_zoom_out"})
        handle_.DirtyVariable(name);
    }
  }

  void zoomBy(double factor)
  {
    if (!timeline_)
      return;
    TimelineControl& control = timeline_->control();
    control.zoomTo(factor == 0 ? 1 : std::clamp(control.zoom() * factor, 1.0, control.largestZoom()));
  }

  // --- playback --------------------------------------------------------------

  void seek(double time)
  {
    if (!loaded_)
      return;
    time_ = std::max(0.0, time);
    media_->seek(time_);
    if (timeline_)
      timeline_->control().setPlayhead(time_);
    showTime();
    showTools();
  }

  void seekBy(double seconds)
  {
    const TimeRange range = exportRange(present());
    seek(std::clamp(time_ + seconds, range.start, std::max(range.start, range.end)));
  }

  void togglePlay()
  {
    if (!loaded_)
      return;
    if (media_->playing()) {
      media_->pause();
      time_ = media_->position();
    } else {
      const TimeRange range = exportRange(present());
      if (time_ < range.start - 1e-3 || time_ >= range.end - 0.02)
        seek(range.start);
      media_->play();
    }
    player_->flash(media_->playing());
    runtime().requestFrame();
  }

  // --- stills and waveforms --------------------------------------------------

  void requestWaveforms()
  {
    const int buckets = static_cast<int>(std::clamp(duration_ * 50, 2400.0, 200000.0));
    const auto alive = alive_;
    for (const contract::AudioTrackInfo& track : tracks_) {
      const int stream = track.streamIndex;
      waveTokens_.push_back(app::services().library().waveform(
          clip_.id, stream, buckets, [this, alive, stream, name = track.name](Result<contract::WaveformData> result) {
            if (!*alive)
              return;
            if (!result) { // the lane stays empty, which looks like silence
              toast("The waveform of \"" + name + "\" could not be read.", ToastKind::Info, {}, result.error());
              return;
            }
            std::vector<float> values;
            values.reserve(result->peaks.size());
            for (const double peak : result->peaks)
              values.push_back(static_cast<float>(peak));
            peaks_[stream] = std::make_shared<const Peaks>(result->duration > 0 ? result->duration : duration_, std::move(values));
            shownPeaks_ = SIZE_MAX;
            applyState();
          }));
    }
  }

  // Called while the timeline draws, so the asking happens afterwards. While
  // stills are still coming, a scrolling view waits a moment before it asks
  // for more.
  void stillsWanted(const std::vector<double>& times)
  {
    wantedStills_ = times;
    if (stillTimer_)
      return;
    const auto alive = alive_;
    auto ask = [this, alive] {
      stillTimer_ = 0;
      if (*alive)
        askForStills();
    };
    if (stillJobs_.empty()) {
      stillTimer_ = kAsking; // no second request before this one ran
      runtime::post(ask);
    } else {
      stillTimer_ = runtime::after(kStillsDelay, ask);
    }
  }

  void askForStills()
  {
    if (!media_ || !timeline_ || timeline_->control().lanes().empty())
      return;
    const std::set<double> wanted(wantedStills_.begin(), wantedStills_.end());
    // Requests for a part that scrolled away are not worth finishing.
    std::erase_if(stillJobs_, [&](StillJob& job) {
      const bool useful = std::any_of(job.left.begin(), job.left.end(), [&](double t) { return wanted.count(t) > 0; });
      if (!useful) {
        job.token.cancel();
        for (const double t : job.left)
          pendingStills_.erase(t);
      }
      return !useful;
    });
    std::vector<double> times;
    for (const double t : wanted)
      if (!pendingStills_.count(t))
        times.push_back(t);
    if (times.empty())
      return;
    const TimelineMetrics& m = timeline_->control().metrics();
    const int height = std::max(8, static_cast<int>(std::lround(m.together - 2 * m.inset)));
    const double aspect = clip_.width && clip_.height && *clip_.height > 0 ? double(*clip_.width) / *clip_.height : 16.0 / 9;
    const int width = static_cast<int>(std::ceil(height * aspect));
    pendingStills_.insert(times.begin(), times.end());
    const auto alive = alive_;
    StillJob entry;
    entry.left = {times.begin(), times.end()};
    entry.token = media_->stills(times, width, height, [this, alive, times](size_t index, media::Image&& image) {
      if (!*alive || index >= times.size() || !timeline_)
        return;
      pendingStills_.erase(times[index]);
      for (StillJob& running : stillJobs_)
        running.left.erase(times[index]);
      timeline_->addStill(times[index], image);
    });
    stillJobs_.push_back(std::move(entry));
    std::erase_if(stillJobs_, [](const StillJob& running) { return running.left.empty(); });
  }

  void showDroppedFrames(int segment)
  {
    if (segment < 0 || !clip_.lag || segment >= static_cast<int>(clip_.lag->segments.size())) {
      v_.tip.clear();
    } else {
      const contract::ClipLagSegment& lag = clip_.lag->segments[static_cast<size_t>(segment)];
      const auto frames = static_cast<long long>(lag.lagged + lag.skipped);
      v_.tip = std::to_string(frames) + (frames == 1 ? " dropped frame (" : " dropped frames (") +
               services::perfCauseLabel(lag.cause) + ")";
      v_.tipX = pointer_.x - root_->GetAbsoluteLeft() + 12 * scale();
      v_.tipY = pointer_.y - root_->GetAbsoluteTop() + 16 * scale();
    }
    handle_.DirtyVariable("tip");
    handle_.DirtyVariable("tip_x");
    handle_.DirtyVariable("tip_y");
  }

  // --- menus -----------------------------------------------------------------

  void timelineMenu(const Hit& hit, Rml::Vector2f at)
  {
    if (!loaded_)
      return;
    std::vector<MenuItem> items;
    const State& state = present();
    if (!hit.clip.empty()) {
      const Track owner = owningTrack(state, hit.track);
      const std::vector<Clip> clips = trackClips(state, owner);
      const Clip* clip = findClip(clips, hit.clip);
      const bool inside = clip && time_ > clip->timelineStart && time_ < clip->end();
      const Selection target{owner, hit.clip};
      items.push_back({.label = "Split linked clips", .shortcut = "S", .disabled = !inside,
                       .action = [this, target] { commit(splitLinkedClips(present(), time_, false, target)); }});
      items.push_back({.label = "Split only this clip", .shortcut = "Alt+S", .disabled = !inside,
                       .action = [this, target] { commit(splitLinkedClips(present(), time_, true, target)); }});
      items.push_back({.label = "Trim nearer edge to playhead", .disabled = !inside,
                       .action = [this, target] { commit(trimClipToPlayhead(present(), target.track, target.clip, time_)); }});
      items.push_back({.label = "Delete clip", .shortcut = "Del", .danger = true,
                       .action = [this, target] { commit(deleteClip(present(), target.track, target.clip)); }});
      items.push_back(MenuItem::line());
    }
    if (const AudioTrack* track = findAudio(state, hit.track)) {
      addTrackItems(*track, items);
      items.push_back(MenuItem::line());
    }
    if (!state.audio.empty()) {
      items.push_back({.label = state.audioLinked ? "Separate audio tracks" : "Link audio to video",
                       .action = [this] { toggleLink(); }});
      items.push_back({.label = v_.tracksOpen ? "Collapse audio tracks" : "Expand audio tracks", .action = [this] { toggleTracks(); }});
    }
    items.push_back({.label = "Reset timeline", .disabled = !v_.canReset, .action = [this] { reset(); }});
    openMenu({.anchor = timeline_, .point = at, .label = "Timeline"}, std::move(items));
  }

  void addTrackItems(const AudioTrack& track, std::vector<MenuItem>& items)
  {
    const int stream = track.info.streamIndex;
    items.push_back({.label = track.muted ? "Unmute track" : "Mute track",
                     .action = [this, stream, muted = track.muted] { changeTrack(stream, {.muted = !muted}); }});
    items.push_back({.label = "Include in the export", .checked = track.included,
                     .action = [this, stream, included = track.included] { changeTrack(stream, {.included = !included}); }});
    items.push_back({.label = "Reset track volume", .disabled = track.volume == 1,
                     .action = [this, stream] { changeTrack(stream, {.volume = 1.0}); }});
    items.push_back({.label = "Delete track", .danger = true,
                     .action = [this, stream] { commit(deleteAudioTrack(present(), stream)); }});
  }

  void labelMenu(Rml::Event& event)
  {
    Rml::Element* label = event.GetTargetElement();
    while (label && !label->IsClassSet("editor-label"))
      label = label->GetParentNode();
    const AudioTrack* track = label ? findAudio(present(), label->GetAttribute<int>("data-track", kVideo)) : nullptr;
    if (!track || !loaded_)
      return;
    std::vector<MenuItem> items;
    addTrackItems(*track, items);
    openContextMenu(event, std::move(items));
  }

  // --- keys ------------------------------------------------------------------

  void addShortcuts()
  {
    const ShortcutOptions held{.repeat = true};
    shortcut("Space", [this] { togglePlay(); });
    shortcut("S", [this] { split(false); });
    shortcut("Alt+S", [this] { split(true); });
    shortcut("Shift+S", [this] { split(true); }); // what older versions of Shard used
    shortcut("Del", [this] { deleteSelected(); });
    shortcut("Backspace", [this] { deleteSelected(); });
    shortcut("Ctrl+Z", [this] { undo(); }, held);
    shortcut("Ctrl+Y", [this] { redo(); }, held);
    shortcut("Ctrl+Shift+Z", [this] { redo(); }, held);
    shortcut("Left", [this] { seekBy(-kSeekStep); }, held);
    shortcut("Right", [this] { seekBy(kSeekStep); }, held);
    shortcut("Shift+Left", [this] { seekBy(-frameTime()); }, held);
    shortcut("Shift+Right", [this] { seekBy(frameTime()); }, held);
    shortcut("Home", [this] { seek(exportRange(present()).start); });
    shortcut("End", [this] { seek(exportRange(present()).end); });
    shortcut("F2", [this] { startRename(); });
    shortcut("Esc", [this] { escape(); });
  }

  double frameTime() const { return clip_.fps && *clip_.fps > 0 ? 1 / *clip_.fps : 1.0 / 30; }

  // Ends whatever is going on, the innermost first.
  void escape()
  {
    if (timeline_ && timeline_->control().active()) {
      timeline_->control().cancel();
    } else if (v_.renaming) {
      finishRename(false);
    } else if (v_.theatre) {
      player_->setFullscreen(false);
    } else if (v_.paneOpen) {
      v_.paneOpen = false;
      dirty();
    }
  }

  // --- rename ----------------------------------------------------------------

  void startRename()
  {
    if (!v_.canRename || v_.exporting)
      return;
    v_.renaming = true;
    v_.renameText = v_.name;
    focusRename_ = true;
    dirty();
  }

  void finishRename(bool apply)
  {
    if (!v_.renaming)
      return;
    v_.renaming = false;
    dirty();
    const std::string name = dom::trimmed(v_.renameText);
    if (!apply || name.empty() || name == v_.name)
      return;
    // The player keeps the file open; Windows does not rename open files.
    const bool wasPlaying = media_->playing();
    media_->close();
    const auto alive = alive_;
    app::services().library().rename(clip_.id, name, [this, alive, wasPlaying](Result<contract::ClipRecord> result) {
      if (!*alive)
        return;
      if (result) {
        clip_ = result.value();
        v_.name = services::fromPath(services::toPath(clip_.path).stem());
        v_.fileName = services::clipFileName(clip_);
      } else {
        toast("The clip could not be renamed: " + result.error(), ToastKind::Error);
      }
      media_->open(clip_.path);
      media_->setPlan(plan_);
      media_->seek(time_);
      if (wasPlaying)
        media_->play();
      dirty();
    });
  }

  // --- export ----------------------------------------------------------------

  std::unique_ptr<ClipExport> newExport()
  {
    return std::make_unique<ClipExport>(runtime(), [this] { return root(); }, [this] { showExport(); });
  }

  void startExport()
  {
    if (!v_.canExport || v_.exporting)
      return;
    if (media_->playing())
      togglePlay();
    v_.renaming = false;
    export_->start(clip_, toPlan(present()));
  }

  void showExport()
  {
    v_.exporting = export_->running();
    v_.exportPercent = export_->percent();
    v_.exportPhase = export_->text();
    dirty();
  }

  Shown v_;
  Rml::DataModelHandle handle_;
  Rml::Element* root_ = nullptr;
  TimelineElement* timeline_ = nullptr;
  PlayerElement* player_ = nullptr;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  contract::ClipRecord clip_;
  std::unique_ptr<EditorMedia> media_;
  std::unique_ptr<ClipExport> export_;
  std::vector<contract::AudioTrackInfo> tracks_;
  bool tracksKnown_ = false, loaded_ = false, failed_ = false, playing_ = false, waitingForLibrary_ = false;
  double duration_ = 0;
  History history_;
  State original_;
  media::TimelinePlan plan_;
  double time_ = 0, lastFrame_ = 0;
  std::optional<Track> sliding_; // the track whose volume slider is being dragged

  PeakMap peaks_;
  size_t shownPeaks_ = 0;
  std::vector<services::CancelToken> waveTokens_;
  std::vector<double> wantedStills_;
  std::set<double> pendingStills_;
  std::vector<StillJob> stillJobs_;
  runtime::TimerId stillTimer_ = 0;

  float inspectorWidth_ = kInspectorWidth, shownInspector_ = 0, shownTimeline_ = 0;
  float timelineHeights_[2] = {}; // dp, without and with audio rows; 0 follows the lanes
  bool twoColumns_ = false, focusRename_ = false;
  unsigned shownVersion_ = 0;
  Rml::Vector2f pointer_;
};

} // namespace

} // namespace shard::ui::editor

namespace shard::ui::app {

void registerEditorPage(Runtime& runtime)
{
  editor::TimelineElement::registerTag();
  editor::registerControls();
  runtime.addStyle("rcss/editor.rcss");
  runtime.router().add("editor", [] { return std::make_unique<editor::EditorPage>(); });
  // It may end with a notice, whichever page is open.
  runtime.onUnload([] { return !editor::runningExport(); });
}

} // namespace shard::ui::app
