#include "app/shell.h"

#include "app/app.h"
#include "app/format.h"
#include "app/pages/settings/sources.h"
#include "editor/clip_export.h"
#include "runtime/runtime.h"
#include "services/core_messages.h"
#include "services/library_query.h"
#include "shard/util/duration.h"
#include "widgets/menu.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/DataModelHandle.h>

#include <algorithm>

namespace shard::ui::app {

namespace {

constexpr float kFullSidebarFrom = 1080; // dp of window width

std::string subjectState(const services::CaptureStatus& status, services::CorePhase phase)
{
  using services::CorePhase;
  if (phase == CorePhase::Starting || phase == CorePhase::Stopped)
    return "Starting";
  if (phase == CorePhase::Restarting)
    return "Restarting";
  if (status.subject.kind == "none")
    return status.recording ? "Recording" : "Waiting for a game";
  if (!status.replayActive || status.bufferedSeconds < 1)
    return "Buffer is filling";
  return util::formatDuration(status.bufferedSeconds) + " ready to save";
}

} // namespace

Shell::Shell(Runtime& runtime) : runtime_(runtime)
{
  collapsed_ = recall("shell.collapsed", false);
  auto& all = services();
  subscriptions_.push_back(all.capture().changed.subscribe([this](const auto&) { refresh(); }));
  subscriptions_.push_back(all.core().statusChanged.subscribe([this](const auto&) { refresh(); }));
  subscriptions_.push_back(all.storage().changed.subscribe([this](const auto&) { refresh(); }));
  subscriptions_.push_back(settings::sources().updates->changed.subscribe([this](const auto&) { refresh(); }));
  subscriptions_.push_back(all.settings().changed.subscribe([this](const auto&) { refresh(); }));
  subscriptions_.push_back(editor::runningExportChanged().subscribe([this] { showExport(); }));
  frame_ = runtime_.onFrame([this] { return layout(); });
  bind();
  nameToggle();
  refresh();
}

Shell::~Shell()
{
  if (clock_)
    runtime::cancelTimer(clock_);
  runtime_.context().RemoveDataModel("shell");
}

void Shell::load() { runtime_.loadShell("rml/shell.rml"); }

void Shell::bind()
{
  auto data = runtime_.context().CreateDataModel("shell");
  data.Bind("name", &shown_.name);
  data.Bind("state", &shown_.state);
  data.Bind("icon", &shown_.icon);
  data.Bind("kind", &shown_.kind);
  data.Bind("tooltip", &shown_.tooltip);
  data.Bind("failed", &shown_.failed);
  data.Bind("saving", &shown_.saving);
  data.Bind("can_save", &shown_.canSave);
  data.Bind("save_title", &shown_.saveTitle);
  data.Bind("save_label", &shown_.saveLabel);
  data.Bind("recording", &shown_.recording);
  data.Bind("can_record", &shown_.canRecord);
  data.Bind("record_time", &shown_.recordTime);
  data.Bind("storage", &shown_.storage);
  data.Bind("storage_limited", &shown_.storageLimited);
  data.Bind("storage_percent", &shown_.storagePercent);
  data.Bind("console", &shown_.console);
  data.Bind("update", &shown_.update);
  data.Bind("update_ready", &shown_.updateReady);
  data.Bind("update_label", &shown_.updateLabel);
  data.Bind("sidebar_label", &shown_.sidebarLabel);
  data.Bind("exporting", &shown_.exporting);
  data.Bind("export_text", &shown_.exportText);
  data.Bind("export_title", &shown_.exportTitle);
  data.Bind("export_percent", &shown_.exportPercent);

  auto on = [&](const char* name, std::function<void()> action) {
    data.BindEventCallback(name, [action = std::move(action)](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { action(); });
  };
  on("toggle_sidebar", [this] {
    collapsed_ = !collapsed_;
    remember("shell.collapsed", collapsed_);
    nameToggle();
  });
  on("save", [this] {
    if (shown_.canSave && !shown_.saving)
      services().capture().saveClip(clipSeconds_);
  });
  data.BindEventCallback("save_menu", [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&) {
    std::vector<MenuItem> items;
    for (const double seconds : kClipLengths)
      items.push_back({.label = "Save " + lastSeconds(seconds),
                       .disabled = seconds > services().capture().status().maxSeconds,
                       .action = [seconds] { services().capture().saveClip(seconds); }});
    openMenu({.anchor = event.GetCurrentElement(), .align = Align::End}, std::move(items));
  });
  on("record", [this] {
    if (shown_.canRecord)
      services().capture().toggleRecording();
  });
  on("restart", [] { services().core().restart(); });
  on("cancel_export", [] {
    if (editor::ClipExport* running = editor::runningExport())
      running->cancel();
  });
  on("open_updates", [] { openSettings("app"); });
  on("dismiss_update", [] { settings::sources().updates->dismiss(); });
  on("open_storage", [] { openSettings("storage"); });
  model_ = data.GetModelHandle();
}

void Shell::nameToggle()
{
  shown_.sidebarLabel = collapsed_ ? "Expand sidebar" : "Collapse sidebar";
  model_.DirtyVariable("sidebar_label");
}

void Shell::refresh()
{
  auto& all = services();
  const services::CaptureStatus& capture = all.capture().status();
  const services::CoreStatus& core = all.core().status();

  clipSeconds_ = recall("capture.clip-seconds", 60.0);
  shown_.failed = core.phase == services::CorePhase::Failed;
  shown_.kind = capture.subject.kind;
  shown_.icon = capture.subject.icon;
  shown_.name = shown_.failed ? "Capture stopped" : capture.subject.kind == "none" ? "Nothing to capture" : capture.subject.title;
  shown_.state = shown_.failed ? core.message : subjectState(capture, core.phase);
  shown_.tooltip = shown_.name + "\n" + shown_.state;
  shown_.saving = capture.saving;
  shown_.canSave = capture.available && capture.replayActive && capture.bufferedSeconds >= 1;
  shown_.saveTitle = "Save " + lastSeconds(clipSeconds_);
  // Without "last": a length such as "12m 30s" has no room for it.
  shown_.saveLabel = "Save " + util::formatDuration(clipSeconds_);
  shown_.recording = capture.recording;
  shown_.canRecord = capture.available && (capture.recording || capture.subject.kind != "none");

  const policy::StorageStatus& storage = all.storage().status();
  const bool limited = storage.limitBytes > 0 && storage.reason != "disabled";
  const double used = limited ? storage.managedBytes : storage.totalBytes;
  shown_.storageLimited = limited;
  shown_.storage = bytesShort(used) + (limited ? " of " + bytesShort(storage.limitBytes) : "") + " used";
  shown_.storagePercent = limited ? static_cast<float>(std::min(100.0, used / storage.limitBytes * 100)) : 0;

  const update::UpdateNotice notice = update::updateNotice(settings::sources().updates->state());
  shown_.update = notice.visible;
  shown_.updateReady = notice.ready;
  shown_.updateLabel = notice.label;
  shown_.console = all.settings().get().app.developerConsole;

  // The clock only runs while it is visible.
  if (capture.recording && !clock_)
    clock_ = runtime::every(1, [this] { clockTick(); });
  else if (!capture.recording && clock_)
    runtime::cancelTimer(std::exchange(clock_, 0));
  clockTick();
  model_.DirtyAllVariables();
}

void Shell::clockTick()
{
  const services::CaptureStatus& capture = services().capture().status();
  shown_.recordTime = capture.recordingStartedAt > 0
                          ? clock((nowMs() - capture.recordingStartedAt) / 1000)
                          : std::string();
  if (model_)
    model_.DirtyVariable("record_time");
}

void Shell::showExport()
{
  const editor::ClipExport* running = editor::runningExport();
  shown_.exporting = running != nullptr;
  if (running) {
    shown_.exportText = running->text();
    shown_.exportTitle = "Exporting " + services::clipDisplayName(running->record()) + "\n" + running->text();
    shown_.exportPercent = running->percent();
  }
  for (const char* name : {"exporting", "export_text", "export_title", "export_percent"})
    model_.DirtyVariable(name);
}

bool Shell::layout()
{
  Rml::ElementDocument* document = runtime_.document();
  Rml::Element* app = document ? document->GetElementById("app") : nullptr;
  if (!app)
    return false;
  // The Capture page may have chosen another length.
  const bool otherLength = recall("capture.clip-seconds", 60.0) != clipSeconds_;
  if (otherLength)
    refresh();
  const float width = static_cast<float>(runtime_.context().GetDimensions().x) / runtime_.scale();
  const bool room = width >= kFullSidebarFrom;
  const char* state = room && !collapsed_ ? "full" : "rail";
  if (app->GetAttribute<Rml::String>("data-sidebar", "") != state)
    app->SetAttribute("data-sidebar", state);
  if (app->HasAttribute("data-room") != room) {
    if (room)
      app->SetAttribute("data-room", "");
    else
      app->RemoveAttribute("data-room");
  }
  return otherLength;
}

} // namespace shard::ui::app
