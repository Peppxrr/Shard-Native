// The data model of the Settings page: what every row shows, and where a
// changed value goes.
#include "app/pages/settings/page.h"

#include "app/format.h"
#include "platform/environment.h"
#include "services/text.h"
#include "shard/policy/recording_priority.h"
#include "shard/policy/replay_policy.h"
#include "widgets/control.h"

#include <algorithm>
#include <cmath>

namespace shard::ui::app::settings {

namespace {

// RmlUi's data model wants numbers as the fields write them.
Rml::String text(double value) { return numberText(value, 3); }

Rml::String percentText(double part) { return std::to_string(static_cast<int>(std::lround(part * 100))) + "%"; }

std::string size(double width, double height) { return text(width) + " \xc3\x97 " + text(height); }

// The saved value stays in the list while it is missing, so that opening the
// page changes nothing.
void addMissing(std::vector<OptionRow>& options, const std::string& value, const std::string& label)
{
  for (const OptionRow& option : options)
    if (option.value == value)
      return;
  options.push_back({value, label});
}

} // namespace

void SettingsPage::registerTypes(Rml::DataModelConstructor& data)
{
  if (auto s = data.RegisterStruct<OptionRow>()) {
    s.RegisterMember("value", &OptionRow::value);
    s.RegisterMember("label", &OptionRow::label);
  }
  data.RegisterArray<std::vector<OptionRow>>();
  if (auto s = data.RegisterStruct<ThemeRow>()) {
    s.RegisterMember("id", &ThemeRow::id);
    s.RegisterMember("name", &ThemeRow::name);
    s.RegisterMember("about", &ThemeRow::about);
    s.RegisterMember("error", &ThemeRow::error);
    s.RegisterMember("bg0", &ThemeRow::bg0);
    s.RegisterMember("bg1", &ThemeRow::bg1);
    s.RegisterMember("bg3", &ThemeRow::bg3);
    s.RegisterMember("stroke", &ThemeRow::stroke);
    s.RegisterMember("fg", &ThemeRow::fg);
    s.RegisterMember("fg3", &ThemeRow::fg3);
    s.RegisterMember("accent", &ThemeRow::accent);
    s.RegisterMember("chosen", &ThemeRow::chosen);
  }
  data.RegisterArray<std::vector<ThemeRow>>();
  if (auto s = data.RegisterStruct<ThemeOptionRow>()) {
    s.RegisterMember("key", &ThemeOptionRow::key);
    s.RegisterMember("name", &ThemeOptionRow::name);
    s.RegisterMember("about", &ThemeOptionRow::about);
    s.RegisterMember("type", &ThemeOptionRow::type);
    s.RegisterMember("value", &ThemeOptionRow::value);
    s.RegisterMember("color", &ThemeOptionRow::color);
    s.RegisterMember("text", &ThemeOptionRow::text);
    s.RegisterMember("least", &ThemeOptionRow::least);
    s.RegisterMember("most", &ThemeOptionRow::most);
    s.RegisterMember("step", &ThemeOptionRow::step);
    s.RegisterMember("on", &ThemeOptionRow::on);
    s.RegisterMember("choices", &ThemeOptionRow::choices);
  }
  data.RegisterArray<std::vector<ThemeOptionRow>>();
  if (auto s = data.RegisterStruct<DropRow>()) {
    s.RegisterMember("what", &DropRow::what);
    s.RegisterMember("why", &DropRow::why);
    s.RegisterMember("where", &DropRow::where);
  }
  data.RegisterArray<std::vector<DropRow>>();
  if (auto s = data.RegisterStruct<SourceRow>()) {
    s.RegisterMember("kind", &SourceRow::kind);
    s.RegisterMember("label", &SourceRow::label);
    s.RegisterMember("device", &SourceRow::device);
    s.RegisterMember("app", &SourceRow::app);
    s.RegisterMember("icon", &SourceRow::icon);
    s.RegisterMember("gain", &SourceRow::gain);
    s.RegisterMember("percent", &SourceRow::percent);
    s.RegisterMember("enabled", &SourceRow::enabled);
    s.RegisterMember("voicemeeter", &SourceRow::voicemeeter);
    s.RegisterMember("devices", &SourceRow::devices);
  }
  data.RegisterArray<std::vector<SourceRow>>();
  if (auto s = data.RegisterStruct<ShortcutRow>()) {
    s.RegisterMember("name", &ShortcutRow::name);
    s.RegisterMember("action", &ShortcutRow::action);
    s.RegisterMember("keys", &ShortcutRow::keys);
    s.RegisterMember("prompt", &ShortcutRow::prompt);
    s.RegisterMember("error", &ShortcutRow::error);
    s.RegisterMember("seconds", &ShortcutRow::seconds);
    s.RegisterMember("capturing", &ShortcutRow::capturing);
  }
  data.RegisterArray<std::vector<ShortcutRow>>();
  if (auto s = data.RegisterStruct<UpdateButtonRow>()) {
    s.RegisterMember("label", &UpdateButtonRow::label);
    s.RegisterMember("primary", &UpdateButtonRow::primary);
    s.RegisterMember("enabled", &UpdateButtonRow::enabled);
    s.RegisterMember("busy", &UpdateButtonRow::busy);
  }
  data.RegisterArray<std::vector<UpdateButtonRow>>();
  if (auto s = data.RegisterStruct<UpdateRow>()) {
    s.RegisterMember("title", &UpdateRow::title);
    s.RegisterMember("message", &UpdateRow::message);
    s.RegisterMember("versions", &UpdateRow::versions);
    s.RegisterMember("download_title", &UpdateRow::downloadTitle);
    s.RegisterMember("percent_text", &UpdateRow::percentText);
    s.RegisterMember("amount", &UpdateRow::amount);
    s.RegisterMember("hint", &UpdateRow::hint);
    s.RegisterMember("schedule", &UpdateRow::schedule);
    s.RegisterMember("error", &UpdateRow::error);
    s.RegisterMember("downloading", &UpdateRow::downloading);
    s.RegisterMember("percent", &UpdateRow::percent);
    s.RegisterMember("buttons", &UpdateRow::buttons);
  }
  data.RegisterArray<std::vector<Rml::String>>();
}

void SettingsPage::bindValues(Rml::DataModelConstructor& data)
{
  using contract::Settings;
  using Rml::Variant;

  data.Bind("linux", &linux_);

  // Appearance
  data.Bind("themes", &themes_);
  data.Bind("custom_themes", &customThemes_);
  data.BindFunc("theme_query", [this](Variant& out) { out = themeQuery_; }, [this](const Variant& in) {
    themeQuery_ = in.Get<Rml::String>();
    refresh();
  });
  data.Bind("theme_name", &themeName_);
  data.Bind("theme_options", &themeOptions_);
  data.Bind("theme_drops", &drops_);
  data.Bind("theme_folder", &themeFolder_);
  data.Bind("theme_error", &themeError_);

  // Capture
  bindSetting(data, "mode", [](const Settings& s) { return s.capture.mode; }, [](Settings& s, const Variant& v) { s.capture.mode = v.Get<Rml::String>(); });
  bindSetting(data, "monitor", [](const Settings& s) { return std::to_string(s.capture.monitor); }, [](Settings& s, const Variant& v) { s.capture.monitor = v.Get<int>(); });
  data.Bind("monitors", &monitors_);
  data.BindFunc("vkcapture_active", [this](Variant& out) { out = linux_ && services().system().vkcaptureActive(); });
  bindSetting(data, "vkcapture", [](const Settings& s) { return s.app.vkcaptureAllGames; }, [](Settings& s, const Variant& v) { s.app.vkcaptureAllGames = v.Get<bool>(); });
  bindSetting(data, "replay_seconds", [](const Settings& s) { return text(s.replay.maxSeconds); }, [](Settings& s, const Variant& v) { s.replay.maxSeconds = v.Get<double>(); });
  data.BindFunc("replay_least", [this](Variant& out) { out = text(policy::replayHotkeyMinimum(draft())); });
  bindSetting(data, "replay_mb", [](const Settings& s) { return text(std::round(s.replay.maxMb)); }, [](Settings& s, const Variant& v) { s.replay.maxMb = v.Get<double>(); });
  bindSetting(data, "stop_delay", [](const Settings& s) { return text(s.game.graceSeconds); }, [](Settings& s, const Variant& v) { s.game.graceSeconds = v.Get<double>(); });

  // Video
  bindSetting(data, "quality", [](const Settings& s) { return s.video.custom ? Rml::String("custom") : s.video.preset; }, [this](Settings& s, const Variant& v) {
    Size display;
    for (const auto& monitor : monitorList_)
      if (monitor.index == s.capture.monitor)
        display = {static_cast<int>(monitor.width), static_cast<int>(monitor.height)};
    chooseQuality(s.video, v.Get<Rml::String>(), display);
  });
  bindSetting(data, "width", [](const Settings& s) { return std::to_string(s.video.width); }, [](Settings& s, const Variant& v) { s.video.width = v.Get<int>(); });
  bindSetting(data, "height", [](const Settings& s) { return std::to_string(s.video.height); }, [](Settings& s, const Variant& v) { s.video.height = v.Get<int>(); });
  bindSetting(data, "bitrate", [](const Settings& s) { return text(s.video.bitrateKbps / 1000.0); },
              [](Settings& s, const Variant& v) { s.video.bitrateKbps = static_cast<int>(std::lround(v.Get<double>() * 1000)); });
  bindSetting(data, "fps", [](const Settings& s) { return std::to_string(s.video.fps); }, [](Settings& s, const Variant& v) { s.video.fps = v.Get<int>(); });
  data.BindFunc("low_fps", [this](Variant& out) { out = std::min(30, draft().video.fps); });
  data.BindFunc("fps_choice", [this](Variant& out) { out = otherFps_ ? Rml::String("other") : std::to_string(draft().video.fps); }, [this](const Variant& in) {
    const auto choice = in.Get<Rml::String>();
    otherFps_ = choice == "other";
    edit([&](Settings& s) {
      if (!otherFps_)
        s.video.fps = in.Get<int>();
    });
  });
  bindSetting(data, "encoder", [](const Settings& s) { return s.video.encoder; }, [](Settings& s, const Variant& v) { s.video.encoder = v.Get<Rml::String>(); });
  data.Bind("encoders", &encoders_);
  data.Bind("encoder_about", &encoderAbout_);
  bindSetting(data, "x264_preset", [](const Settings& s) { return s.video.x264Preset; }, [](Settings& s, const Variant& v) { s.video.x264Preset = v.Get<Rml::String>(); });

  // Export
  bindSetting(data, "export_mb", [](const Settings& s) { return text(s.exportSettings.targetMb); }, [](Settings& s, const Variant& v) { s.exportSettings.targetMb = v.Get<double>(); });
  bindSetting(data, "export_resolution", [](const Settings& s) { return s.exportSettings.resolution; },
              [](Settings& s, const Variant& v) { s.exportSettings.resolution = v.Get<Rml::String>(); });
  bindSetting(data, "export_encoder", [](const Settings& s) { return s.exportSettings.encoder; }, [](Settings& s, const Variant& v) { s.exportSettings.encoder = v.Get<Rml::String>(); });
  data.Bind("export_encoders", &exportEncoders_);

  // Audio
  data.Bind("sources", &sources_);
  data.BindFunc("sources_full", [this](Variant& out) { out = sources_.size() >= policy::kMaxAudioSources; });
  bindSetting(data, "clip_sound", [](const Settings& s) { return s.app.clipSound; }, [](Settings& s, const Variant& v) { s.app.clipSound = v.Get<bool>(); });
  data.BindFunc("sound_path", [this](Variant& out) { out = draft().app.clipSoundPath; });
  data.BindFunc("sound_name", [this](Variant& out) {
    const std::string& path = draft().app.clipSoundPath;
    out = path.empty() ? Rml::String("Built-in. A WAV, MP3, OGG, FLAC or M4A file works too.") : services::fileName(path);
  });
  bindSetting(data, "sound_volume", [](const Settings& s) { return text(std::clamp(s.app.clipSoundVolume, 0.0, 1.0)); },
              [](Settings& s, const Variant& v) { s.app.clipSoundVolume = v.Get<double>(); });
  data.BindFunc("sound_percent", [this](Variant& out) { out = percentText(std::clamp(draft().app.clipSoundVolume, 0.0, 1.0)); });
  data.Bind("sound_error", &soundError_);

  // Shortcuts
  data.Bind("shortcuts", &shortcuts_);
  data.Bind("elevated", &elevated_);

  // Storage
  data.BindFunc("custom_folder", [this](Variant& out) { out = !services::trimText(draft().storage.clipsDir).empty(); });
  data.BindFunc("clips_folder", [this](Variant& out) {
    const std::string folder = services::trimText(draft().storage.clipsDir);
    out = folder.empty() ? services().storage().defaultClipsFolder() : folder;
  });
  data.Bind("folder_error", &folderError_);
  data.Bind("storage_state", &storageState_);
  data.Bind("storage_used", &storageUsed_);
  data.Bind("storage_kept", &storageKept_);
  data.Bind("storage_limited", &storageLimited_);
  data.Bind("storage_percent", &storagePercent_);
  data.Bind("storage_notice", &storageNotice_);
  data.Bind("storage_error", &storageError_);
  data.Bind("can_clean", &canClean_);
  data.Bind("cleaning", &cleaning_);
  bindSetting(data, "cleanup", [](const Settings& s) { return s.storage.autoCleanup; }, [](Settings& s, const Variant& v) { s.storage.autoCleanup = v.Get<bool>(); });
  bindSetting(data, "limit_gb", [](const Settings& s) { return text(s.storage.limitGb); }, [](Settings& s, const Variant& v) { s.storage.limitGb = v.Get<double>(); });
  bindSetting(data, "delete_edited", [](const Settings& s) { return s.storage.deleteEdited; }, [](Settings& s, const Variant& v) { s.storage.deleteEdited = v.Get<bool>(); });
  data.BindFunc("large_video", [this](Variant& out) { out = numberText(policy::largeVideoBytes(draft().storage) / policy::kGib, 1) + " GB"; });

  data.Bind("import_state", &importState_);
  data.Bind("import_text", &importText_);
  data.Bind("import_name", &importName_);
  data.Bind("import_running", &importRunning_);
  data.Bind("import_percent", &importPercent_);
  data.Bind("import_result", &importResult_);
  data.Bind("import_errors", &importErrors_);
  data.Bind("import_errors_open", &importErrorsOpen_);
  data.Bind("import_error", &importError_);

  // App
  bindSetting(data, "notifications", [](const Settings& s) { return s.app.notificationStyle; }, [](Settings& s, const Variant& v) { s.app.notificationStyle = v.Get<Rml::String>(); });
  data.BindFunc("startup", [this](Variant& out) { out = draft().app.startWithWindows; });
  bindSetting(data, "tray", [](const Settings& s) { return s.app.minimizeToTray; }, [](Settings& s, const Variant& v) { s.app.minimizeToTray = v.Get<bool>(); });
  data.BindFunc("acceleration", [this](Variant& out) { out = draft().app.hardwareAcceleration; });
  bindSetting(data, "console", [](const Settings& s) { return s.app.developerConsole; }, [](Settings& s, const Variant& v) { s.app.developerConsole = v.Get<bool>(); });
  data.Bind("priority", &priority_);
  data.Bind("priority_ready", &priorityReady_);
  data.Bind("priority_state", &priorityState_);
  data.Bind("priority_status", &priorityStatus_);
  data.Bind("priority_hags", &priorityHags_);
  data.Bind("priority_message", &priorityMessage_);
  data.Bind("priority_stale", &priorityStale_);
  data.Bind("diagnostics_saved", &diagnosticsSaved_);
  data.Bind("diagnostics_error", &diagnosticsError_);
  data.Bind("diagnostics_busy", &diagnosticsBusy_);
  data.Bind("update", &update_);
  data.Bind("update_notes", &updateNotes_);
}

// --- appearance --------------------------------------------------------------

void SettingsPage::showThemes()
{
  themes_.clear();
  themeOptions_.clear();
  drops_.clear();
  customThemes_ = false;
  const ThemeCatalog* catalog = sources().themes.get();
  if (!catalog)
    return;
  themeFolder_ = catalog->folder();
  const std::string& chosen = draft().appearance.theme;
  std::map<std::string, std::string> standard;
  for (const ThemeEntry& theme : catalog->themes())
    if (theme.meta.id == "default")
      standard = theme.tokens;
  for (const ThemeEntry& theme : catalog->themes()) {
    const auto& meta = theme.meta;
    customThemes_ = customThemes_ || meta.kind == "custom";
    const std::string author = meta.author.value_or(""), about = meta.description.value_or("");
    if (meta.id == chosen) {
      themeName_ = meta.name;
      for (const ThemeDrop& drop : theme.drops)
        drops_.push_back({drop.what, drop.why, drop.where});
      for (const auto& [key, declared] : theme.options) {
        ThemeOptionRow row;
        row.key = key;
        row.name = declared.name;
        row.about = declared.description.value_or("");
        row.type = declared.type;
        const auto found = theme.values.find(key);
        const shard::themes::ThemeValue value = found == theme.values.end() ? shard::themes::ThemeValue{} : found->second;
        if (declared.type == "boolean") {
          row.on = value.boolValue;
        } else if (declared.type == "range") {
          row.value = text(value.numberValue);
          row.text = row.value + declared.unit;
          row.least = text(declared.min);
          row.most = text(declared.max);
          row.step = text(declared.step);
        } else {
          row.value = value.stringValue;
          row.color = declared.type == "color" ? value.stringValue : "transparent";
        }
        for (const auto& choice : declared.choices)
          row.choices.push_back({choice.value, choice.label});
        themeOptions_.push_back(std::move(row));
      }
    }
    if (!matches(themeQuery_, meta.name + " " + meta.id + " " + author + " " + about))
      continue;
    const auto token = [&](const char* name) {
      const auto own = theme.tokens.find(name);
      return own != theme.tokens.end() ? own->second : standard[name];
    };
    ThemeRow row;
    row.id = meta.id;
    row.name = meta.name;
    row.error = meta.error.value_or("");
    row.about = !about.empty() && !author.empty() && meta.kind == "custom" ? about + ", by " + author : !about.empty() ? about : !author.empty() ? "By " + author : "Custom theme";
    row.bg0 = token("--bg-0");
    row.bg1 = token("--bg-1");
    row.bg3 = token("--bg-3");
    row.stroke = token("--stroke");
    row.fg = token("--fg");
    row.fg3 = token("--fg-3");
    row.accent = token("--accent");
    row.chosen = meta.id == chosen;
    themes_.push_back(std::move(row));
  }
}

// --- displays and encoders ---------------------------------------------------

void SettingsPage::showEncoders()
{
  monitors_.clear();
  for (const auto& monitor : monitorList_)
    monitors_.push_back({std::to_string(monitor.index), monitor.name + ", " + size(monitor.width, monitor.height) + (monitor.primary ? " (primary)" : "")});
  if (!monitors_.empty())
    addMissing(monitors_, std::to_string(draft().capture.monitor), "Display " + std::to_string(draft().capture.monitor + 1) + " (not connected)");

  const std::string& encoder = draft().video.encoder;
  encoders_ = {{"auto", "Automatic"}};
  encoderAbout_ = encoder == "auto" ? "H.264 on the graphics card, or on the processor if that fails" : encoderList_.empty() ? "Looking for encoders" : "Not available on this PC";
  for (const auto& info : encoderList_) {
    encoders_.push_back({info.id, info.label});
    if (info.id == encoder) {
      std::string codec = info.codec;
      std::transform(codec.begin(), codec.end(), codec.begin(), [](char c) { return static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c); });
      encoderAbout_ = (info.hardware ? "Graphics card, " : "Processor, ") + codec;
    }
  }
  addMissing(encoders_, encoder, encoderLabel(encoder) + (encoderList_.empty() ? "" : " (not available)"));

  exportEncoders_ = {{"auto", "Automatic"}};
  for (const auto& info : exportEncoderList_)
    exportEncoders_.push_back({info.id, info.label});
  addMissing(exportEncoders_, draft().exportSettings.encoder, draft().exportSettings.encoder + (exportEncoderList_.empty() ? "" : " (not available)"));
}

// --- audio -------------------------------------------------------------------

void SettingsPage::showSources()
{
  const auto& configured = draft().audioSources;
  sources_.clear();
  for (size_t i = 0; i < configured.size(); ++i) {
    const contract::AudioSourceConfig& source = configured[i];
    SourceRow row;
    row.kind = source.kind;
    row.label = sourceLabel(source.kind);
    row.device = source.id;
    row.gain = text(source.gain);
    row.percent = percentText(source.gain);
    row.enabled = source.enabled;
    if (source.kind == "process") {
      const std::string app = sourceApp(source);
      row.app = typedApp_ && typedApp_->first == i ? typedApp_->second : app;
      if (const auto icon = icons_.find(app); icon != icons_.end())
        row.icon = icon->second;
    } else {
      for (const Choice& choice : deviceChoices(configured, i, devices_))
        row.devices.push_back({choice.value, choice.label});
      for (const auto& device : devices_)
        row.voicemeeter = row.voicemeeter || (device.isVoicemeeter && device.id == source.id && device.isInput == (source.kind == "input"));
    }
    sources_.push_back(std::move(row));
  }
}

// --- shortcuts ---------------------------------------------------------------

void SettingsPage::showShortcuts()
{
  shortcuts_.clear();
  for (const contract::HotkeyEntry& hotkey : draft().hotkeys) {
    ShortcutRow row;
    row.name = hotkey.label;
    row.action = hotkey.action;
    row.seconds = text(clipSeconds(hotkey));
    row.keys = hotkey.accelerator;
    row.capturing = hotkey.id == capturing_;
    row.prompt = prompt_.empty() ? "Press keys" : prompt_;
    if (hotkey.id == captureErrorId_)
      row.error = captureError_;
    // Why the saved keys do not work, for example because another program has
    // them.
    if (row.error.empty() && !row.capturing)
      for (const auto& status : services().hotkeys().status())
        if (status.id == hotkey.id && status.accelerator == hotkey.accelerator && !status.ok)
          row.error = status.error;
    shortcuts_.push_back(std::move(row));
  }
  elevated_.clear();
  for (const auto& notice : services().capture().status().notices)
    if (notice.id == "elevated-game")
      elevated_ = notice.text + " " + notice.detail;
  if (model_) {
    model_.DirtyVariable("shortcuts");
    model_.DirtyVariable("elevated");
  }
}

// --- storage -----------------------------------------------------------------

void SettingsPage::showStorage()
{
  const contract::StorageSettings& rules = draft().storage;
  const bool changed = storageRulesDiffer(rules, draft_.saved().storage);
  if (!changed) {
    preview_.reset();
    previewFor_.reset();
  } else if (!previewFor_ || storageRulesDiffer(*previewFor_, rules)) {
    previewFor_ = rules;
    services().storage().preview(rules, safe([this, rules](services::Result<policy::StorageStatus> result) {
      if (!previewFor_ || storageRulesDiffer(*previewFor_, rules))
        return;
      preview_ = result ? std::optional(result.value()) : std::nullopt;
      refresh();
    }));
  }
  const policy::StorageStatus& status = changed && preview_ ? *preview_ : services().storage().status();
  storageState_ = status.reason;
  storageLimited_ = status.limitBytes > 0;
  storageUsed_ = storageLimited_ ? bytesShort(status.managedBytes) + " of " + bytesShort(status.limitBytes) + " used" : bytesShort(status.totalBytes) + " in the library";
  storageKept_ = storageLimited_ && status.keptBytes > 0 ? bytesShort(status.keptBytes) + " kept separately" : "";
  storagePercent_ = storageLimited_ ? static_cast<float>(std::min(100.0, status.managedBytes / status.limitBytes * 100)) : 0;
  storageNotice_ = storageNotice(status, changed);
  canClean_ = status.reason == "needs-review" && !changed;
}

// --- app ---------------------------------------------------------------------

void SettingsPage::showPriority()
{
  const contract::RecordingPriorityStatus& status = services().capture().recordingPriority();
  const policy::RecordingPriorityEffect effect = policy::recordingPriorityEffect(status);
  const bool hags = policy::recordingPriorityLimitedByHags(status) && effect.state != "busy";
  priority_ = status.enabled;
  priorityState_ = effect.state;
  priorityReady_ = effect.state != "loading" && effect.state != "unsupported" && effect.state != "busy";
  priorityStatus_ = effect.state == "busy"          ? "Waiting for Windows to approve"
                    : effect.state == "active" && !hags ? "Active. Recording has GPU priority."
                    : effect.state == "unsupported" && linux_ ? "Only available on Windows"
                                                    : "";
  priorityHags_ = hags ? policy::kHagsPriorityText : "";
  priorityMessage_ = status.message ? *status.message : effect.problem ? policy::recordingPriorityProblemText(*effect.problem) : "";
  priorityStale_ = status.enabled && status.installed && !status.current && !status.busy;
}

void SettingsPage::showUpdate()
{
  const update::UpdateView view = update::updateView(sources().updates->state(), [](double ms) { return platform::formatLocalTime(static_cast<int64_t>(ms)).time; },
                                                  sources().updates->developerFeed());
  update_.title = view.title;
  update_.message = view.message;
  update_.error = view.error;
  update_.versions = "Version " + view.installedVersion + (view.newVersion.empty() ? "" : ", new version " + view.newVersion);
  update_.downloading = view.downloading;
  update_.downloadTitle = view.downloadTitle;
  update_.percentText = view.percentText;
  update_.percent = static_cast<float>(std::max(0.0, view.percent));
  update_.amount = view.amount + (view.speed.empty() ? "" : ", " + view.speed);
  update_.hint = view.hint;
  update_.schedule = view.schedule;
  update_.buttons.clear();
  updateActions_.clear();
  for (const update::UpdateButton& button : view.buttons) {
    update_.buttons.push_back({button.label, button.primary, button.enabled, button.busy});
    updateActions_.push_back(button.action);
  }
  updateNotes_.clear();
  for (size_t at = 0; at < view.releaseNotes.size();) {
    const size_t end = std::min(view.releaseNotes.find('\n', at), view.releaseNotes.size());
    const std::string line = services::trimText(view.releaseNotes.substr(at, end - at));
    if (!line.empty())
      updateNotes_.push_back(line);
    at = end + 1;
  }
}

} // namespace shard::ui::app::settings
