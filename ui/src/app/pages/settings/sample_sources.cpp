// Made-up themes, updates and export encoders for pictures and sample runs.
#include "app/pages/settings/sources.h"
#include "runtime/tasks.h"

#include <algorithm>

namespace shard::ui::app::settings {

namespace {

using shard::themes::ThemeOption;
using shard::themes::ThemeValue;

void later(services::StatusCallback done)
{
  if (done)
    runtime::post([done = std::move(done)] { done(services::okStatus()); });
}

ThemeEntry custom(const char* id, const char* name, const char* author, const char* description, std::map<std::string, std::string> tokens)
{
  ThemeEntry entry;
  entry.meta.id = id;
  entry.meta.name = name;
  if (*author)
    entry.meta.author = author;
  entry.meta.version = "1.0.0";
  if (*description)
    entry.meta.description = description;
  entry.tokens = std::move(tokens);
  return entry;
}

ThemeOption option(const char* type, const char* name, const char* description)
{
  ThemeOption out;
  out.type = type;
  out.name = name;
  if (*description)
    out.description = description;
  return out;
}

class SampleThemes final : public ThemeCatalog {
public:
  SampleThemes() : themes_(builtInThemes())
  {
    ThemeEntry glow = custom("sample", "Sea glass", "Robin", "Deep teal with warm highlights",
                             {{"--bg-0", "#0b1519"}, {"--bg-1", "#122127"}, {"--bg-2", "#1b2c33"}, {"--bg-3", "#263b42"}, {"--stroke", "#2c4047"},
                              {"--fg", "#e5f0eb"}, {"--fg-3", "#93aaa9"}, {"--accent", "#85dcc4"}, {"--accent-ink", "#0a1b1a"}});
    ThemeOption accent = option("color", "Accent color", "Buttons, sliders and the open page");
    accent.stringDefault = "#85dcc4";
    ThemeOption text = option("range", "Text size", "");
    text.numberDefault = 14;
    text.min = 12;
    text.max = 18;
    text.unit = "px";
    ThemeOption corners = option("select", "Corners", "");
    corners.stringDefault = "round";
    corners.choices = {{"round", "Round"}, {"square", "Square"}};
    ThemeOption compact = option("boolean", "Compact rows", "Less space between clips and settings");
    glow.options = {{"accent", accent}, {"text-size", text}, {"corners", corners}, {"compact", compact}};
    glow.drops = {{"theme.css:24", "color-mix() in --accent-soft", "Not supported. The value of the Default theme is used."},
                  {"pages.css:61", "backdrop-filter on .clip__meta", "Only available in dialogs."}};
    themes_.push_back(std::move(glow));
    resetValues(themes_.back());

    themes_.push_back(custom("paper", "Paper", "Mika", "Light, for bright rooms",
                             {{"--bg-0", "#f6f5f2"}, {"--bg-1", "#ffffff"}, {"--bg-2", "#ffffff"}, {"--bg-3", "#e9e7e1"}, {"--stroke", "#dbd8d0"},
                              {"--fg", "#22211e"}, {"--fg-3", "#77736a"}, {"--accent", "#b4532a"}, {"--accent-ink", "#ffffff"}}));
    themes_.push_back(custom("terminal", "Terminal", "", "Green on black, monospaced",
                             {{"--bg-0", "#050805"}, {"--bg-1", "#0a100a"}, {"--bg-2", "#0f180f"}, {"--bg-3", "#172517"}, {"--stroke", "#1c2e1c"},
                              {"--fg", "#b7f5b7"}, {"--fg-3", "#5f9a5f"}, {"--accent", "#3ddc5b"}, {"--accent-ink", "#041004"}}));
    ThemeEntry broken = custom("neon-grid", "Neon grid", "vexel", "", {});
    broken.meta.error = "theme.json: \"schema\" must be 1.";
    themes_.push_back(std::move(broken));
  }

  const std::vector<ThemeEntry>& themes() const override { return themes_; }
  std::string folder() const override { return "C:\\Users\\Sam\\AppData\\Roaming\\Shard\\Themes"; }
  void reload(services::StatusCallback done) override { later(std::move(done)); }
  void setOption(const std::string& id, const std::string& key, ThemeValue value, services::StatusCallback done) override
  {
    for (ThemeEntry& theme : themes_)
      if (theme.meta.id == id) {
        if (key == "accent")
          theme.tokens["--accent"] = value.stringValue;
        theme.values[key] = std::move(value);
      }
    changed.emit();
    later(std::move(done));
  }
  void resetOptions(const std::string& id, services::StatusCallback done) override
  {
    for (ThemeEntry& theme : themes_)
      if (theme.meta.id == id)
        resetValues(theme);
    changed.emit();
    later(std::move(done));
  }

private:
  static void resetValues(ThemeEntry& theme)
  {
    for (const auto& [key, declared] : theme.options)
      theme.values[key] = declared.type == "boolean" ? ThemeValue::boolean(declared.boolDefault)
                          : declared.type == "range" ? ThemeValue::num(declared.numberDefault)
                                                     : ThemeValue::str(declared.stringDefault);
    if (const auto accent = theme.values.find("accent"); accent != theme.values.end())
      theme.tokens["--accent"] = accent->second.stringValue;
  }
  std::vector<ThemeEntry> themes_;
};

class SampleUpdates final : public UpdateSource {
public:
  explicit SampleUpdates(const std::string& scenario)
  {
    state_.mode = "installed";
    state_.currentVersion = "0.2.0";
    state_.status = "up-to-date";
    state_.lastCheckedAt = 1'797'504'300'000.0;
    if (scenario == "replay") {
      newVersion("available");
    } else if (scenario == "starting") {
      state_.status = "checking";
    } else if (scenario == "desktop") {
      newVersion("downloading");
      state_.progress = contract::UpdateProgress{34, 12.7e6, 37.2e6, 4.4e6};
    } else if (scenario == "recording") {
      newVersion("downloaded");
      state_.message = "Stop your recording before restarting to update.";
    } else if (scenario == "problems") {
      newVersion("error");
      state_.retry = "download";
      state_.message = "Could not download or verify the update. Check your connection and free disk space, then try again.";
    } else if (scenario == "empty") {
      state_.mode = state_.status = "disabled";
      state_.message = "Updates are disabled in development builds.";
    } else if (scenario == "idle") {
      newVersion("downloaded");
    }
  }
  const contract::UpdateState& state() const override { return state_; }
  void perform(update::UpdateAction action) override
  {
    using update::UpdateAction;
    switch (action) {
    case UpdateAction::Check: become("up-to-date"); break;
    case UpdateAction::Download: become("downloaded"); break;
    case UpdateAction::Install: become("installing"); break;
    case UpdateAction::Schedule: state_.installOnNextLaunch = true; break;
    case UpdateAction::Unschedule: state_.installOnNextLaunch = false; break;
    case UpdateAction::OpenRelease: break;
    }
    changed.emit(state_);
  }
  void dismiss() override
  {
    state_.dismissed = true;
    changed.emit(state_);
  }

private:
  void newVersion(const char* status)
  {
    state_.status = status;
    state_.version = "0.2.1";
    state_.releaseNotes = "Clips keep their game when two games run.\nThe library opens faster with thousands of clips.\nFixes a capture that stayed black after a resolution change.";
  }
  void become(const char* status)
  {
    state_.status = status;
    state_.message.reset();
    state_.progress.reset();
  }
  contract::UpdateState state_;
};

} // namespace

Sources sampleSources(const std::string& scenario)
{
  Sources out;
  out.themes = std::make_unique<SampleThemes>();
  out.updates = std::make_unique<SampleUpdates>(scenario);
  out.exportEncoders = [](auto done) {
    runtime::post([done = std::move(done)] {
      done(services::Result<std::vector<services::VideoEncoderInfo>>::success({
          {"h264_nvenc", "NVENC H.264", "h264", "nvidia", true},
          {"hevc_nvenc", "NVENC HEVC", "hevc", "nvidia", true},
          {"av1_nvenc", "NVENC AV1", "av1", "nvidia", true},
          {"libx264", "x264 (processor)", "h264", "cpu", false},
          {"libx265", "x265 HEVC (processor)", "hevc", "cpu", false},
      }));
    });
  };
  return out;
}

} // namespace shard::ui::app::settings
