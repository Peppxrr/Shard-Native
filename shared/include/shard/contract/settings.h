// Shard cross-language contract: settings JSON (app side settings.json).
//
// Ported from app/src/shared/contracts.ts. The JSON wire format and the
// settings file written by the old Electron app must stay compatible:
// defaults, field names and upgrade-on-load rules are preserved exactly.
//
// Types live in shard::contract so they can coexist with the core's own
// config.h types (core/src/config.h uses shard::*).
#pragma once

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace shard::contract {

// ---------------------------------------------------------------------------
// Settings (app/src/shared/contracts.ts)
// ---------------------------------------------------------------------------

struct AudioSourceConfig {
  std::string id;     // WASAPI device id, or "default"; ignored for "process"
  std::string name;
  std::string kind;   // input | output | process
  std::optional<std::string> window; // "::<exe>" descriptor for kind == "process"
  double gain = 1.0;  // 0..2
  bool enabled = true;
  // kind == "process" only. The app always saves true; the core still treats
  // a missing value as false.
  bool excludeFromDesktop = false;
};

struct CaptureSettings {
  std::string mode = "auto"; // auto | screen | game
  int monitor = 0;
};

struct VideoSettings {
  std::string encoder = "auto";
  std::string preset = "medium"; // low | medium | high | custom
  bool custom = false;
  int bitrateKbps = 0; // custom / explicit override (0 = preset-derived)
  int fps = 60;
  int width = 1920;
  int height = 1080;
  std::string x264Preset = "veryfast";
};

struct ReplaySettings {
  double maxSeconds = 600; // time cap of the RAM ring
  double maxMb = 2048;     // byte cap of the RAM ring
};

struct GameSettings {
  bool autoRecord = false;
  double graceSeconds = 15;      // stop delay for inactive replay capture and ended game auto-recording
  bool verboseDetection = false; // structured [GameDetection] logs on core stderr
};

struct HotkeyEntry {
  std::string id;
  std::string label;
  std::string accelerator; // Electron accelerator, e.g. "F8"
  std::string action;      // save_clip | toggle_record
  std::optional<double> durationSec; // save_clip
  std::optional<std::string> durationUnit; // sec | min persisted display unit
};

struct ExportSettings {
  double targetMb = 10; // Discord free cap
  std::string encoder = "auto";
  std::string resolution = "source"; // source | 1080p | 720p | 480p | 360p
};

struct StorageSettings {
  // Remove oldest ordinary clips once they exceed limitGb. Recordings,
  // favorites, large videos and (by default) edited exports are kept.
  bool autoCleanup = true;
  double limitGb = 20;
  // Base directory for clip storage; empty = default (userData).
  std::string clipsDir;
  bool deleteEdited = false;
};

struct AppSettings {
  // overlay | windows | off
  std::string notificationStyle = "overlay";
  bool startWithWindows = false;
  bool minimizeToTray = true;
  bool clipSound = true;
  double clipSoundVolume = 0.8;
  std::string clipSoundPath;
  bool developerConsole = false;
  bool hardwareAcceleration = true;
  bool recordingPriority = false;
  bool vkcaptureAllGames = false;
};

struct AppearanceSettings {
  std::string theme = "default";
};

struct Settings {
  AppearanceSettings appearance;
  CaptureSettings capture;
  VideoSettings video;
  ReplaySettings replay;
  GameSettings game;
  std::vector<AudioSourceConfig> audioSources;
  StorageSettings storage;
  AppSettings app;
  std::vector<HotkeyEntry> hotkeys;
  ExportSettings exportSettings;
};

// DEFAULT_SETTINGS exactly as in contracts.ts.
const Settings& defaultSettings();
Settings makeDefaultSettings();

// JSON conversion. Unknown properties are ignored on read; serialization
// emits fields in the same order as the old TypeScript defaults so canonical
// files round-trip with identical content.
nlohmann::json audioSourceToJson(const AudioSourceConfig& source);
AudioSourceConfig audioSourceFromJson(const nlohmann::json& j);
nlohmann::json toJson(const Settings& s);
Settings fromJson(const nlohmann::json& j); // raw read without normalization

// Deep-merge a parsed settings object with DEFAULT_SETTINGS (arrays replace).
nlohmann::json deepMerge(const nlohmann::json& base, const nlohmann::json& patch);

// Full upgrade-on-load: deep merge + normalizeSettings rules from
// app/src/main/settings.ts + reconcileReplaySettings (no previous).
Settings normalizeSettings(const nlohmann::json& parsed);
Settings loadSettingsText(const std::string& text);
std::string serializeSettings(const Settings& s); // pretty JSON, 2 spaces

} // namespace shard::contract
