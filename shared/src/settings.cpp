#include "shard/contract/settings.h"

#include "shard/policy/replay_policy.h"
#include "shard/util/json.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace shard::contract {

namespace {

nlohmann::json num(double value)
{
  if (std::isfinite(value) && value == std::floor(value) && std::fabs(value) < 1e15)
    return static_cast<int64_t>(value);
  return value;
}

const nlohmann::json& objectSection(const nlohmann::json& j, const char* key)
{
  if (!j.is_object() || !j.contains(key) || !j[key].is_object())
    throw std::runtime_error(std::string("settings section is not an object: ") + key);
  return j[key];
}

} // namespace

Settings makeDefaultSettings()
{
  Settings s;
  s.appearance.theme = "default";
  s.capture = {};
  s.video = {};
  s.replay = {600, 2048};
  s.game = {false, 15, false};
  s.audioSources = {};
  s.storage = {true, 20, "", false};
  s.app = {"overlay", false, true, true, 0.8, "", false, true, false, false};
  s.exportSettings = {10, "auto", "source"};
  s.hotkeys = {
      {"save_60", "Save last minute", "F8", "save_clip", 60, std::string("min")},
      {"save_300", "Save last 5 minutes", "F9", "save_clip", 300, std::string("min")},
      {"record", "Toggle recording", "F10", "toggle_record", std::nullopt, std::nullopt},
  };
  return s;
}

const Settings& defaultSettings()
{
  static const Settings kDefaults = makeDefaultSettings();
  return kDefaults;
}

nlohmann::json audioSourceToJson(const AudioSourceConfig& source)
{
  nlohmann::json j = {{"id", source.id}, {"name", source.name}, {"kind", source.kind}};
  if (source.window)
    j["window"] = *source.window;
  j["gain"] = source.gain;
  j["enabled"] = source.enabled;
  if (source.kind == "process" && source.excludeFromDesktop)
    j["excludeFromDesktop"] = true;
  return j;
}

AudioSourceConfig audioSourceFromJson(const nlohmann::json& j)
{
  AudioSourceConfig c;
  if (!j.is_object())
    return c;
  c.id = util::jsonStringOr(j, "id", "");
  c.name = util::jsonStringOr(j, "name", "");
  c.kind = util::jsonStringOr(j, "kind", "output");
  if (j.contains("window") && j["window"].is_string())
    c.window = j["window"].get<std::string>();
  c.gain = util::jsonNumberOr(j, "gain", 1.0);
  c.enabled = util::jsonBoolOr(j, "enabled", true);
  c.excludeFromDesktop = j.value("excludeFromDesktop", false) && j["excludeFromDesktop"].is_boolean();
  if (c.kind != "process")
    c.excludeFromDesktop = false;
  return c;
}

nlohmann::json toJson(const Settings& s)
{
  nlohmann::json hotkeys = nlohmann::json::array();
  for (const auto& h : s.hotkeys) {
    nlohmann::json entry = {{"id", h.id}, {"label", h.label}, {"accelerator", h.accelerator}, {"action", h.action}};
    if (h.durationSec)
      entry["durationSec"] = num(*h.durationSec);
    if (h.durationUnit)
      entry["durationUnit"] = *h.durationUnit;
    hotkeys.push_back(std::move(entry));
  }
  nlohmann::json sources = nlohmann::json::array();
  for (const auto& source : s.audioSources)
    sources.push_back(audioSourceToJson(source));

  return nlohmann::json{
      {"appearance", {{"theme", s.appearance.theme}}},
      {"capture", {{"mode", s.capture.mode}, {"monitor", s.capture.monitor}}},
      {"video",
       {{"encoder", s.video.encoder},
        {"preset", s.video.preset},
        {"custom", s.video.custom},
        {"bitrateKbps", s.video.bitrateKbps},
        {"fps", s.video.fps},
        {"width", s.video.width},
        {"height", s.video.height},
        {"x264Preset", s.video.x264Preset}}},
      {"replay", {{"maxSeconds", num(s.replay.maxSeconds)}, {"maxMb", num(s.replay.maxMb)}}},
      {"game",
       {{"autoRecord", s.game.autoRecord},
        {"graceSeconds", num(s.game.graceSeconds)},
        {"verboseDetection", s.game.verboseDetection}}},
      {"audio", {{"sources", std::move(sources)}}},
      {"storage",
       {{"autoCleanup", s.storage.autoCleanup},
        {"limitGb", num(s.storage.limitGb)},
        {"clipsDir", s.storage.clipsDir},
        {"deleteEdited", s.storage.deleteEdited}}},
      {"app",
       {{"notificationStyle", s.app.notificationStyle},
        {"startWithWindows", s.app.startWithWindows},
        {"minimizeToTray", s.app.minimizeToTray},
        {"clipSound", s.app.clipSound},
        {"clipSoundVolume", s.app.clipSoundVolume},
        {"clipSoundPath", s.app.clipSoundPath},
        {"developerConsole", s.app.developerConsole},
        {"hardwareAcceleration", s.app.hardwareAcceleration},
        {"recordingPriority", s.app.recordingPriority},
        {"vkcaptureAllGames", s.app.vkcaptureAllGames}}},
      {"export",
       {{"targetMb", num(s.exportSettings.targetMb)},
        {"encoder", s.exportSettings.encoder},
        {"resolution", s.exportSettings.resolution}}},
      {"hotkeys", std::move(hotkeys)},
  };
}

Settings fromJson(const nlohmann::json& j)
{
  if (!j.is_object())
    throw std::runtime_error("settings root is not an object");
  Settings s = makeDefaultSettings();

  const auto& appearance = objectSection(j, "appearance");
  s.appearance.theme = util::jsonStringOr(appearance, "theme", "default");

  const auto& capture = objectSection(j, "capture");
  s.capture.mode = util::jsonStringOr(capture, "mode", "auto");
  s.capture.monitor = util::jsonIntOr(capture, "monitor", 0);

  const auto& video = objectSection(j, "video");
  s.video.encoder = util::jsonStringOr(video, "encoder", "auto");
  s.video.preset = util::jsonStringOr(video, "preset", "medium");
  s.video.custom = util::jsonBoolOr(video, "custom", false);
  s.video.bitrateKbps = util::jsonIntOr(video, "bitrateKbps", 0);
  s.video.fps = util::jsonIntOr(video, "fps", 60);
  s.video.width = util::jsonIntOr(video, "width", 1920);
  s.video.height = util::jsonIntOr(video, "height", 1080);
  s.video.x264Preset = util::jsonStringOr(video, "x264Preset", "veryfast");

  const auto& replay = objectSection(j, "replay");
  s.replay.maxSeconds = util::jsonNumberOr(replay, "maxSeconds", 600);
  s.replay.maxMb = util::jsonNumberOr(replay, "maxMb", 2048);

  const auto& game = objectSection(j, "game");
  s.game.autoRecord = util::jsonBoolOr(game, "autoRecord", false);
  s.game.graceSeconds = util::jsonNumberOr(game, "graceSeconds", 15);
  s.game.verboseDetection = util::jsonBoolOr(game, "verboseDetection", false);

  const auto& audio = objectSection(j, "audio");
  if (!audio.contains("sources") || !audio["sources"].is_array())
    throw std::runtime_error("audio.sources is not an array");
  for (const auto& item : audio["sources"])
    s.audioSources.push_back(audioSourceFromJson(item));

  const auto& storage = objectSection(j, "storage");
  s.storage.autoCleanup = util::jsonBoolOr(storage, "autoCleanup", true);
  s.storage.limitGb = util::jsonNumberOr(storage, "limitGb", 20);
  s.storage.clipsDir = util::jsonStringOr(storage, "clipsDir", "");
  s.storage.deleteEdited = util::jsonBoolOr(storage, "deleteEdited", false);

  const auto& app = objectSection(j, "app");
  s.app.notificationStyle = util::jsonStringOr(app, "notificationStyle", "overlay");
  s.app.startWithWindows = util::jsonBoolOr(app, "startWithWindows", false);
  s.app.minimizeToTray = util::jsonBoolOr(app, "minimizeToTray", true);
  s.app.clipSound = util::jsonBoolOr(app, "clipSound", true);
  s.app.clipSoundVolume = util::jsonNumberOr(app, "clipSoundVolume", 0.8);
  s.app.clipSoundPath = util::jsonStringOr(app, "clipSoundPath", "");
  s.app.developerConsole = util::jsonBoolOr(app, "developerConsole", false);
  s.app.hardwareAcceleration = util::jsonBoolOr(app, "hardwareAcceleration", true);
  s.app.recordingPriority = util::jsonBoolOr(app, "recordingPriority", false);
  s.app.vkcaptureAllGames = util::jsonBoolOr(app, "vkcaptureAllGames", false);

  const auto& exp = objectSection(j, "export");
  s.exportSettings.targetMb = util::jsonNumberOr(exp, "targetMb", 10);
  s.exportSettings.encoder = util::jsonStringOr(exp, "encoder", "auto");
  s.exportSettings.resolution = util::jsonStringOr(exp, "resolution", "source");

  if (!j.contains("hotkeys") || !j["hotkeys"].is_array())
    throw std::runtime_error("hotkeys is not an array");
  s.hotkeys.clear();
  for (const auto& item : j["hotkeys"]) {
    HotkeyEntry h;
    if (!item.is_object())
      continue;
    h.id = util::jsonStringOr(item, "id", "");
    h.label = util::jsonStringOr(item, "label", "");
    h.accelerator = util::jsonStringOr(item, "accelerator", "");
    h.action = util::jsonStringOr(item, "action", "save_clip");
    if (item.contains("durationSec") && item["durationSec"].is_number())
      h.durationSec = item["durationSec"].get<double>();
    if (item.contains("durationUnit") && item["durationUnit"].is_string())
      h.durationUnit = item["durationUnit"].get<std::string>();
    s.hotkeys.push_back(std::move(h));
  }
  return s;
}

nlohmann::json deepMerge(const nlohmann::json& base, const nlohmann::json& patch)
{
  if (!base.is_object() || !patch.is_object())
    return patch;
  nlohmann::json out = base;
  for (auto it = patch.begin(); it != patch.end(); ++it) {
    const auto& v = it.value();
    const auto baseIt = out.find(it.key());
    if (v.is_object() && baseIt != out.end() && baseIt->is_object())
      out[it.key()] = deepMerge(*baseIt, v);
    else
      out[it.key()] = v;
  }
  return out;
}

Settings normalizeSettings(const nlohmann::json& parsed)
{
  nlohmann::json j = deepMerge(toJson(defaultSettings()), parsed);

  if (!j.is_object())
    throw std::runtime_error("settings root is not an object");
  if (!j.contains("app") || !j["app"].is_object())
    throw std::runtime_error("app is not an object");
  if (!j.contains("appearance") || !j["appearance"].is_object()) {
    j["appearance"] = {{"theme", "default"}};
  } else {
    auto& appearance = j["appearance"];
    if (!appearance.contains("theme") || !appearance["theme"].is_string()) {
      j["appearance"] = {{"theme", "default"}};
    } else {
      std::string theme = util::toLowerAscii(util::trimAscii(appearance["theme"].get<std::string>()));
      for (char& c : theme) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok)
          c = '-';
      }
      if (theme.empty())
        theme = "default";
      appearance["theme"] = theme;
    }
  }

  auto& app = j["app"];
  // clipSound volume/path migration
  if (!app.contains("clipSoundVolume") || !app["clipSoundVolume"].is_number() ||
      !std::isfinite(app["clipSoundVolume"].get<double>())) {
    app["clipSoundVolume"] = 0.8;
  } else {
    const double v = app["clipSoundVolume"].get<double>();
    app["clipSoundVolume"] = std::min(1.0, std::max(0.0, v));
  }
  if (!app.contains("clipSoundPath") || !app["clipSoundPath"].is_string()) {
    app["clipSoundPath"] = "";
  } else {
    std::string p = app["clipSoundPath"].get<std::string>();
    if (p.size() > 1024)
      p.resize(1024);
    app["clipSoundPath"] = p;
  }
  // hardwareAcceleration defaults to true when missing (older installs)
  if (!app.contains("hardwareAcceleration") || !app["hardwareAcceleration"].is_boolean())
    app["hardwareAcceleration"] = true;
  // Elevation and session environment writes are strictly opt-in.
  app["recordingPriority"] = app.contains("recordingPriority") && app["recordingPriority"].is_boolean() &&
                             app["recordingPriority"].get<bool>();
  app["vkcaptureAllGames"] = app.contains("vkcaptureAllGames") && app["vkcaptureAllGames"].is_boolean() &&
                             app["vkcaptureAllGames"].get<bool>();

  if (!j.contains("export") || !j["export"].is_object())
    throw std::runtime_error("export is not an object");
  auto& exp = j["export"];
  if (exp.value("resolution", std::string()) == "auto")
    exp["resolution"] = "source";
  if (exp.contains("codec") && exp["codec"].is_string()) {
    if (exp["codec"].get<std::string>() == "h264")
      exp["encoder"] = "libx264";
    else if (exp["codec"].get<std::string>() == "h265")
      exp["encoder"] = "libx265";
  }
  exp.erase("codec");
  exp.erase("audioBitrateKbps");

  if (!j.contains("storage") || !j["storage"].is_object())
    throw std::runtime_error("storage is not an object");
  auto& storage = j["storage"];
  // Older versions used a zero limit to turn cleanup off.
  if (!storage.contains("limitGb") || !storage["limitGb"].is_number() ||
      !std::isfinite(storage["limitGb"].get<double>()) || storage["limitGb"].get<double>() <= 0) {
    storage["autoCleanup"] = false;
    storage["limitGb"] = 20;
  }

  if (!j.contains("game") || !j["game"].is_object())
    throw std::runtime_error("game is not an object");
  j["game"].erase("gamesPath");
  j["game"].erase("launchers");

  if (!j.contains("hotkeys") || !j["hotkeys"].is_array())
    throw std::runtime_error("hotkeys is not an array");
  for (auto& hotkey : j["hotkeys"]) {
    if (!hotkey.is_object())
      continue;
    const std::string action = util::jsonStringOr(hotkey, "action", "");
    if (action != "save_clip" || (hotkey.contains("durationUnit") && !hotkey["durationUnit"].is_null()))
      continue;
    double duration = 60;
    if (hotkey.contains("durationSec") && hotkey["durationSec"].is_number())
      duration = hotkey["durationSec"].get<double>();
    const bool wholeMinutes = duration >= 60 && std::fmod(duration, 60.0) == 0.0;
    hotkey["durationUnit"] = wholeMinutes ? "min" : "sec";
  }

  if (!j.contains("audio") || !j["audio"].is_object() || !j["audio"].contains("sources") ||
      !j["audio"]["sources"].is_array())
    throw std::runtime_error("audio.sources is not an array");
  for (auto& source : j["audio"]["sources"]) {
    if (!source.is_object())
      continue;
    if (source.value("kind", std::string()) == "process")
      source["excludeFromDesktop"] = true;
    else
      source.erase("excludeFromDesktop");
  }

  Settings next = fromJson(j);
  return policy::reconcileReplaySettings(next, std::nullopt);
}

Settings loadSettingsText(const std::string& text)
{
  return normalizeSettings(nlohmann::json::parse(text));
}

std::string serializeSettings(const Settings& s)
{
  return toJson(s).dump(2);
}

} // namespace shard::contract
