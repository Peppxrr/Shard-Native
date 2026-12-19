#include "services/wire_format.h"

#include "shard/util/json.h"

namespace shard::ui::services {

using namespace contract;
using util::jsonBoolOr;
using util::jsonIntOr;
using util::jsonNumberOr;
using util::jsonStringOr;

namespace {

const nlohmann::json& section(const nlohmann::json& j, const char* key)
{
  static const nlohmann::json kEmpty = nlohmann::json::object();
  return j.is_object() && j.contains(key) ? j[key] : kEmpty;
}

std::optional<std::string> textOrNull(const nlohmann::json& j, const char* key)
{
  const auto& value = section(j, key);
  return value.is_string() ? std::optional(value.get<std::string>()) : std::nullopt;
}

template <class T, class Read> std::vector<T> listOf(const nlohmann::json& j, Read read)
{
  std::vector<T> out;
  if (j.is_array())
    for (const auto& item : j)
      if (item.is_object())
        out.push_back(read(item));
  return out;
}

} // namespace

std::vector<std::string> stringsFromJson(const nlohmann::json& j)
{
  std::vector<std::string> out;
  if (j.is_array())
    for (const auto& item : j)
      if (item.is_string())
        out.push_back(item.get<std::string>());
  return out;
}

std::vector<GameInfo> gamesFromJson(const nlohmann::json& j)
{
  return listOf<GameInfo>(j, [](const nlohmann::json& item) {
    GameInfo game;
    game.id = jsonStringOr(item, "id", "");
    game.name = jsonStringOr(item, "name", "");
    game.source = jsonStringOr(item, "source", "discovered");
    game.executables = stringsFromJson(section(item, "executables"));
    game.installPaths = stringsFromJson(section(item, "installPaths"));
    game.launchers = listOf<LauncherRef>(section(item, "launchers"), [](const nlohmann::json& ref) {
      return LauncherRef{jsonStringOr(ref, "type", ""), jsonStringOr(ref, "id", "")};
    });
    game.enabled = jsonBoolOr(item, "enabled", true);
    game.stale = jsonBoolOr(item, "stale", false);
    game.emulator = jsonBoolOr(item, "emulator", false);
    game.productType = textOrNull(item, "productType");
    game.classification = textOrNull(item, "classification");
    return game;
  });
}

GameSessionInfo gameSessionFromJson(const nlohmann::json& j)
{
  GameSessionInfo session;
  session.gameId = jsonStringOr(j, "gameId", "");
  session.name = jsonStringOr(j, "name", "");
  session.exe = jsonStringOr(j, "exe", "");
  session.pid = jsonIntOr(j, "pid", 0);
  if (const auto& pids = section(j, "pids"); pids.is_array())
    for (const auto& pid : pids)
      if (pid.is_number_integer())
        session.pids.push_back(pid.get<int>());
  session.startMs = jsonNumberOr(j, "startMs", 0);
  session.confidence = jsonNumberOr(j, "confidence", 0);
  session.launcher = textOrNull(j, "launcher");
  session.emulator = jsonBoolOr(j, "emulator", false);
  session.primary = jsonBoolOr(j, "primary", false);
  session.path = jsonStringOr(j, "path", "");
  if (const auto& elevated = section(j, "elevated"); elevated.is_boolean())
    session.elevated = elevated.get<bool>();
  return session;
}

std::vector<GameSessionInfo> gameSessionsFromJson(const nlohmann::json& j)
{
  return listOf<GameSessionInfo>(j, gameSessionFromJson);
}

DetectionExplain detectionFromJson(const nlohmann::json& j)
{
  DetectionExplain out;
  out.exe = jsonStringOr(j, "exe", "");
  out.pid = jsonIntOr(j, "pid", 0);
  out.score = jsonIntOr(j, "score", 0);
  out.decision = jsonStringOr(j, "decision", "");
  out.gameId = textOrNull(j, "gameId");
  out.gameName = textOrNull(j, "gameName");
  out.reasons = listOf<DetectionReason>(section(j, "reasons"), [](const nlohmann::json& reason) {
    return DetectionReason{jsonStringOr(reason, "signal", ""), jsonIntOr(reason, "delta", 0),
                           jsonStringOr(reason, "note", "")};
  });
  return out;
}

std::vector<AudioDeviceInfo> audioDevicesFromJson(const nlohmann::json& j)
{
  return listOf<AudioDeviceInfo>(j, [](const nlohmann::json& item) {
    return AudioDeviceInfo{jsonStringOr(item, "id", ""), jsonStringOr(item, "name", ""),
                           jsonBoolOr(item, "isInput", false), jsonBoolOr(item, "isVoicemeeter", false)};
  });
}

std::vector<MonitorInfo> monitorsFromJson(const nlohmann::json& j)
{
  return listOf<MonitorInfo>(j, [](const nlohmann::json& item) {
    MonitorInfo monitor;
    monitor.index = jsonIntOr(item, "index", 0);
    monitor.id = textOrNull(item, "id");
    monitor.name = jsonStringOr(item, "name", "");
    monitor.width = static_cast<uint32_t>(std::max(0, jsonIntOr(item, "width", 0)));
    monitor.height = static_cast<uint32_t>(std::max(0, jsonIntOr(item, "height", 0)));
    monitor.primary = jsonBoolOr(item, "primary", false);
    return monitor;
  });
}

std::vector<VideoEncoderInfo> videoEncodersFromJson(const nlohmann::json& j)
{
  return listOf<VideoEncoderInfo>(j, [](const nlohmann::json& item) {
    return VideoEncoderInfo{jsonStringOr(item, "id", ""), jsonStringOr(item, "label", ""),
                            jsonStringOr(item, "codec", ""), jsonStringOr(item, "vendor", ""),
                            jsonBoolOr(item, "hardware", false)};
  });
}

HotkeyBindResult hotkeyBindResultFromJson(const nlohmann::json& j)
{
  HotkeyBindResult out;
  out.supported = jsonBoolOr(j, "supported", false);
  out.results = listOf<HotkeyBindResultItem>(section(j, "results"), [](const nlohmann::json& item) {
    return HotkeyBindResultItem{jsonStringOr(item, "id", ""), jsonBoolOr(item, "ok", false),
                                jsonStringOr(item, "error", "")};
  });
  return out;
}

CoreState coreStateFromJson(const nlohmann::json& j)
{
  CoreState state;
  const auto& capture = section(j, "capture");
  state.capture.mode = jsonStringOr(capture, "mode", state.capture.mode);
  state.capture.monitor = jsonIntOr(capture, "monitor", state.capture.monitor);
  const auto& subject = section(capture, "subject");
  state.captureSubjectKind = jsonStringOr(subject, "kind", "none");
  state.captureSubjectName = textOrNull(subject, "name");
  const auto& video = section(j, "video");
  state.video.encoder = jsonStringOr(video, "encoder", state.video.encoder);
  state.video.preset = jsonStringOr(video, "preset", state.video.preset);
  state.video.custom = jsonBoolOr(video, "custom", state.video.custom);
  state.video.bitrateKbps = jsonIntOr(video, "bitrateKbps", state.video.bitrateKbps);
  state.video.fps = jsonIntOr(video, "fps", state.video.fps);
  state.video.width = jsonIntOr(video, "width", state.video.width);
  state.video.height = jsonIntOr(video, "height", state.video.height);
  state.video.x264Preset = jsonStringOr(video, "x264Preset", state.video.x264Preset);
  const auto& replay = section(j, "replay");
  state.replay.maxSeconds = jsonNumberOr(replay, "maxSeconds", state.replay.maxSeconds);
  state.replay.maxMb = jsonNumberOr(replay, "maxMb", state.replay.maxMb);
  const auto& game = section(j, "game");
  state.game.autoRecord = jsonBoolOr(game, "autoRecord", state.game.autoRecord);
  state.game.graceSeconds = jsonNumberOr(game, "graceSeconds", state.game.graceSeconds);
  state.game.verboseDetection = jsonBoolOr(game, "verboseDetection", state.game.verboseDetection);
  if (const auto& sources = section(section(j, "audio"), "sources"); sources.is_array())
    for (const auto& source : sources)
      state.audioSources.push_back(audioSourceFromJson(source));
  const auto& ring = section(j, "ring");
  state.ringActive = jsonBoolOr(ring, "active", false);
  state.ringSecondsBuffered = jsonNumberOr(ring, "secondsBuffered", 0);
  state.ringMbUsed = jsonNumberOr(ring, "mbUsed", 0);
  const auto& recording = section(j, "recording");
  state.recordingActive = jsonBoolOr(recording, "active", false);
  state.recordingPath = jsonStringOr(recording, "path", "");
  const auto& foreground = section(j, "foreground");
  state.foregroundExe = jsonStringOr(foreground, "exe", "");
  state.foregroundName = textOrNull(foreground, "name");
  state.foregroundKnown = jsonBoolOr(foreground, "known", false);
  state.foregroundPid = jsonIntOr(foreground, "pid", 0);
  state.sessions = gameSessionsFromJson(section(j, "sessions"));
  const auto& storage = section(j, "storage");
  state.storageLimitGb = jsonNumberOr(storage, "limitGb", 0);
  state.storageClipsDir = jsonStringOr(storage, "clipsDir", "");
  const auto& dirs = section(j, "dirs");
  state.dirsClips = jsonStringOr(dirs, "clips", "");
  state.dirsRecordings = jsonStringOr(dirs, "recordings", "");
  const auto& perf = section(j, "perf");
  if (const auto& session = section(perf, "session"); session.is_object() && !session.empty())
    state.perfSession = perfSessionFromJson(session);
  if (const auto& latest = section(perf, "latest"); latest.is_object() && !latest.empty())
    state.perfLatest = perfSampleFromJson(latest);
  state.version = jsonStringOr(j, "version", "");
  return state;
}

nlohmann::json coreConfig(const Settings& settings, const std::string& gamesPath)
{
  const nlohmann::json all = toJson(settings);
  nlohmann::json game = all["game"];
  game["gamesPath"] = gamesPath;
  return {{"capture", all["capture"]},
          {"video", all["video"]},
          {"replay", all["replay"]},
          {"game", std::move(game)},
          {"audio", all["audio"]},
          {"storage", {{"limitGb", all["storage"]["limitGb"]}, {"clipsDir", all["storage"]["clipsDir"]}}}};
}

} // namespace shard::ui::services
