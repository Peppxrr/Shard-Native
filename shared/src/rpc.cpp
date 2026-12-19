#include "shard/contract/rpc.h"

#include "shard/util/json.h"

#include <cmath>
#include <stdexcept>

namespace shard::contract {

namespace {

bool validCause(const std::string& cause)
{
  return cause == "ok" || cause == "gpu_starved" || cause == "render_stall" || cause == "encoder_overloaded";
}

nlohmann::json vecToJson(const std::vector<std::string>& items)
{
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& item : items)
    arr.push_back(item);
  return arr;
}

std::vector<std::string> stringArray(const nlohmann::json& j, const char* key)
{
  std::vector<std::string> out;
  if (j.is_object() && j.contains(key) && j[key].is_array())
    for (const auto& item : j[key])
      if (item.is_string())
        out.push_back(item.get<std::string>());
  return out;
}

nlohmann::json optionalString(const std::optional<std::string>& value)
{
  return value ? nlohmann::json(*value) : nlohmann::json(nullptr);
}

std::optional<std::string> readOptionalString(const nlohmann::json& j, const char* key)
{
  if (j.is_object() && j.contains(key) && j[key].is_string())
    return j[key].get<std::string>();
  return std::nullopt;
}

} // namespace

bool isKnownRpcMethod(const std::string& method)
{
  for (const char* name : kRpcMethodNames)
    if (method == name)
      return true;
  return false;
}

RpcRequest parseRpcRequest(const std::string& text)
{
  nlohmann::json req;
  try {
    req = nlohmann::json::parse(text);
  } catch (...) {
    throw std::runtime_error("Parse error");
  }
  if (!req.is_object() || !req.contains("method") || !req["method"].is_string())
    throw std::runtime_error("Invalid Request");
  RpcRequest out;
  out.method = req["method"].get<std::string>();
  if (req.contains("id")) {
    out.hasId = true;
    out.id = req["id"];
  }
  if (req.contains("params") && req["params"].is_object())
    out.params = req["params"];
  else
    out.params = nlohmann::json::object();
  return out;
}

nlohmann::json rpcResult(const nlohmann::json& id, const nlohmann::json& result)
{
  return nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

nlohmann::json rpcError(const nlohmann::json& id, int code, const std::string& message)
{
  return nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

nlohmann::json rpcNotification(const std::string& method, const nlohmann::json& params)
{
  return nlohmann::json{{"jsonrpc", "2.0"}, {"method", method}, {"params", params}};
}

const char* coreEventName(CoreEventType type)
{
  switch (type) {
    case CoreEventType::Ready: return "ready";
    case CoreEventType::GameChanged: return "game.changed";
    case CoreEventType::GameSession: return "game.session";
    case CoreEventType::ClipQueued: return "clip.queued";
    case CoreEventType::ClipSaved: return "clip.saved";
    case CoreEventType::ClipDropped: return "clip.dropped";
    case CoreEventType::RecordingState: return "recording.state";
    case CoreEventType::RingStats: return "ring.stats";
    case CoreEventType::PerfStats: return "perf.stats";
    case CoreEventType::Error: return "error";
    case CoreEventType::CaptureSubject: return "capture.subject";
    case CoreEventType::HotkeyPressed: return "hotkey.pressed";
    case CoreEventType::CaptureMethod: return "capture.method";
  }
  return "error";
}

std::optional<CoreEventType> coreEventFromName(const std::string& name)
{
  for (int i = 0; i < 13; ++i) {
    const auto type = static_cast<CoreEventType>(i);
    if (name == coreEventName(type))
      return type;
  }
  return std::nullopt;
}

nlohmann::json toJson(const LauncherRef& v)
{
  return {{"type", v.type}, {"id", v.id}};
}

nlohmann::json toJson(const GameInfo& v)
{
  nlohmann::json j = {{"id", v.id},
                      {"name", v.name},
                      {"source", v.source},
                      {"executables", vecToJson(v.executables)},
                      {"installPaths", vecToJson(v.installPaths)},
                      {"enabled", v.enabled},
                      {"stale", v.stale},
                      {"emulator", v.emulator}};
  nlohmann::json launchers = nlohmann::json::array();
  for (const auto& launcher : v.launchers)
    launchers.push_back(toJson(launcher));
  j["launchers"] = std::move(launchers);
  if (v.productType)
    j["productType"] = *v.productType;
  if (v.classification)
    j["classification"] = *v.classification;
  return j;
}

nlohmann::json toJson(const GameSessionInfo& v)
{
  nlohmann::json pids = nlohmann::json::array();
  for (int pid : v.pids)
    pids.push_back(pid);
  return {{"gameId", v.gameId},
          {"name", v.name},
          {"exe", v.exe},
          {"pid", v.pid},
          {"pids", pids},
          {"startMs", v.startMs},
          {"confidence", v.confidence},
          {"launcher", v.launcher ? nlohmann::json(*v.launcher) : nlohmann::json(nullptr)},
          {"emulator", v.emulator},
          {"primary", v.primary},
          {"path", v.path},
          {"elevated", v.elevated ? nlohmann::json(*v.elevated) : nlohmann::json(nullptr)}};
}

nlohmann::json toJson(const DetectionReason& v)
{
  return {{"signal", v.signal}, {"delta", v.delta}, {"note", v.note}};
}

nlohmann::json toJson(const DetectionExplain& v)
{
  nlohmann::json reasons = nlohmann::json::array();
  for (const auto& reason : v.reasons)
    reasons.push_back(toJson(reason));
  return {{"exe", v.exe},
          {"pid", v.pid},
          {"score", v.score},
          {"decision", v.decision},
          {"gameId", optionalString(v.gameId)},
          {"gameName", optionalString(v.gameName)},
          {"reasons", reasons}};
}

nlohmann::json toJson(const PerfGpuSample& v)
{
  nlohmann::json j = {{"available", v.available}};
  if (v.engine3d)
    j["engine3d"] = *v.engine3d;
  if (v.videoEncode)
    j["videoEncode"] = *v.videoEncode;
  if (v.copy)
    j["copy"] = *v.copy;
  if (v.game3d)
    j["game3d"] = *v.game3d;
  else
    j["game3d"] = nullptr;
  if (v.shard3d)
    j["shard3d"] = *v.shard3d;
  if (v.shardEncode)
    j["shardEncode"] = *v.shardEncode;
  if (v.top3dPid)
    j["top3dPid"] = *v.top3dPid;
  if (v.top3d)
    j["top3d"] = *v.top3d;
  return j;
}

nlohmann::json toJson(const PerfSample& v)
{
  return {{"t", v.t},
          {"active", v.active},
          {"fps", v.fps},
          {"frameTimeMs", v.frameTimeMs},
          {"rendered", v.rendered},
          {"lagged", v.lagged},
          {"encoded", v.encoded},
          {"skipped", v.skipped},
          {"stalled", v.stalled},
          {"backlogMs", v.backlogMs},
          {"renderLagPct", v.renderLagPct},
          {"lostPct", v.lostPct},
          {"encoderSkipPct", v.encoderSkipPct},
          {"gpu", toJson(v.gpu)},
          {"cause", v.cause},
          {"hint", v.hint ? nlohmann::json(*v.hint) : nlohmann::json(nullptr)}};
}

nlohmann::json toJson(const ClipLagSegment& v)
{
  return {{"start", v.start}, {"end", v.end}, {"lagged", v.lagged}, {"skipped", v.skipped}, {"cause", v.cause}};
}

nlohmann::json toJson(const ClipLagInfo& v)
{
  nlohmann::json segments = nlohmann::json::array();
  for (const auto& segment : v.segments)
    segments.push_back(toJson(segment));
  return {{"frames", v.frames},
          {"lagged", v.lagged},
          {"skipped", v.skipped},
          {"cause", v.cause},
          {"segments", segments}};
}

nlohmann::json toJson(const RecordingPriorityStatus& v)
{
  return {{"enabled", v.enabled},
          {"supported", v.supported},
          {"installed", v.installed},
          {"current", v.current},
          {"coreElevated", v.coreElevated},
          {"gpuPriority", v.gpuPriority},
          {"gpuVendor", optionalString(v.gpuVendor)},
          {"hags", v.hags ? nlohmann::json(*v.hags) : nlohmann::json(nullptr)},
          {"busy", v.busy},
          {"message", optionalString(v.message)}};
}

nlohmann::json toJson(const AudioDeviceInfo& v)
{
  return {{"id", v.id}, {"name", v.name}, {"isInput", v.isInput}, {"isVoicemeeter", v.isVoicemeeter}};
}

nlohmann::json toJson(const MonitorInfo& v)
{
  nlohmann::json j = {{"index", v.index}};
  if (v.id)
    j["id"] = *v.id;
  j["name"] = v.name;
  j["width"] = v.width;
  j["height"] = v.height;
  j["primary"] = v.primary;
  return j;
}

nlohmann::json toJson(const ClipRecord& v)
{
  nlohmann::json j = {{"id", v.id},
                      {"path", v.path},
                      {"thumb", v.thumb},
                      {"game", optionalString(v.game)},
                      {"createdAt", v.createdAt},
                      {"durationMs", v.durationMs},
                      {"sizeBytes", v.sizeBytes},
                      {"width", v.width ? nlohmann::json(*v.width) : nlohmann::json(nullptr)},
                      {"height", v.height ? nlohmann::json(*v.height) : nlohmann::json(nullptr)},
                      {"fps", v.fps ? nlohmann::json(*v.fps) : nlohmann::json(nullptr)},
                      {"protected", v.protectedClip},
                      {"source", v.source}};
  if (v.importedFrom)
    j["importedFrom"] = *v.importedFrom;
  if (v.lag)
    j["lag"] = toJson(*v.lag);
  return j;
}

nlohmann::json toJson(const CoreState& v)
{
  nlohmann::json sources = nlohmann::json::array();
  for (const auto& source : v.audioSources)
    sources.push_back(audioSourceToJson(source));
  nlohmann::json sessions = nlohmann::json::array();
  for (const auto& session : v.sessions)
    sessions.push_back(toJson(session));
  nlohmann::json foreground = {{"exe", v.foregroundExe},
                               {"name", optionalString(v.foregroundName)},
                               {"known", v.foregroundKnown},
                               {"pid", v.foregroundPid}};
  nlohmann::json perf = {{"session", nlohmann::json(nullptr)}, {"latest", nlohmann::json(nullptr)}};
  return {{"capture",
           {{"mode", v.capture.mode},
            {"monitor", v.capture.monitor},
            {"subject", {{"kind", v.captureSubjectKind}, {"name", optionalString(v.captureSubjectName)}}}}},
          {"video",
           {{"encoder", v.video.encoder},
            {"preset", v.video.preset},
            {"custom", v.video.custom},
            {"bitrateKbps", v.video.bitrateKbps},
            {"fps", v.video.fps},
            {"width", v.video.width},
            {"height", v.video.height},
            {"x264Preset", v.video.x264Preset}}},
          {"replay", {{"maxSeconds", v.replay.maxSeconds}, {"maxMb", v.replay.maxMb}}},
          {"game",
           {{"autoRecord", v.game.autoRecord},
            {"graceSeconds", v.game.graceSeconds},
            {"verboseDetection", v.game.verboseDetection}}},
          {"audio", {{"sources", sources}}},
          {"ring",
           {{"active", v.ringActive}, {"secondsBuffered", v.ringSecondsBuffered}, {"mbUsed", v.ringMbUsed}}},
          {"recording", {{"active", v.recordingActive}, {"path", v.recordingPath}}},
          {"foreground", foreground},
          {"sessions", sessions},
          {"storage", {{"limitGb", v.storageLimitGb}, {"clipsDir", v.storageClipsDir}}},
          {"dirs", {{"clips", v.dirsClips}, {"recordings", v.dirsRecordings}}},
          {"perf", perf},
          {"version", v.version}};
}

nlohmann::json toJson(const DevConsoleLine& v)
{
  nlohmann::json j = {{"t", v.t}, {"level", v.level}, {"text", v.text}};
  if (v.id)
    j["id"] = *v.id;
  if (v.severity)
    j["severity"] = *v.severity;
  if (v.stream)
    j["stream"] = *v.stream;
  return j;
}

nlohmann::json toJson(const UpdateState& v)
{
  nlohmann::json j = {{"revision", v.revision},
                      {"status", v.status},
                      {"mode", v.mode},
                      {"currentVersion", v.currentVersion}};
  if (v.version)
    j["version"] = *v.version;
  if (v.releaseNotes)
    j["releaseNotes"] = *v.releaseNotes;
  if (v.progress)
    j["progress"] = {{"percent", v.progress->percent},
                     {"transferred", v.progress->transferred},
                     {"total", v.progress->total},
                     {"bytesPerSecond", v.progress->bytesPerSecond}};
  if (v.message)
    j["message"] = *v.message;
  if (v.retry)
    j["retry"] = *v.retry;
  if (v.dismissed)
    j["dismissed"] = *v.dismissed;
  if (v.installOnNextLaunch)
    j["installOnNextLaunch"] = *v.installOnNextLaunch;
  if (v.lastCheckedAt)
    j["lastCheckedAt"] = *v.lastCheckedAt;
  if (v.downloadKind)
    j["downloadKind"] = *v.downloadKind;
  return j;
}

ClipLagInfo clipLagInfoFromJson(const nlohmann::json& value)
{
  ClipLagInfo out;
  if (!value.is_object())
    return out;
  const auto count = [](const nlohmann::json& j, const char* key) -> double {
    if (!j.is_object() || !j.contains(key) || !j[key].is_number())
      return 0;
    const double v = j[key].get<double>();
    return std::isfinite(v) && v >= 0 ? util::jsRound(v) : 0;
  };
  const auto cause = [](const nlohmann::json& j) -> std::string {
    if (j.is_object() && j.contains("cause") && j["cause"].is_string()) {
      const std::string c = j["cause"].get<std::string>();
      if (validCause(c))
        return c;
    }
    return "ok";
  };
  out.frames = count(value, "frames");
  out.lagged = count(value, "lagged");
  out.skipped = count(value, "skipped");
  out.cause = cause(value);
  if (value.contains("segments") && value["segments"].is_array()) {
    for (const auto& item : value["segments"]) {
      if (!item.is_object())
        continue;
      const double start = item.contains("start") && item["start"].is_number() ? item["start"].get<double>() : NAN;
      const double end = item.contains("end") && item["end"].is_number() ? item["end"].get<double>() : NAN;
      if (!std::isfinite(start) || !std::isfinite(end) || end < start || start < 0)
        continue;
      ClipLagSegment segment;
      segment.start = start;
      segment.end = end;
      segment.lagged = count(item, "lagged");
      segment.skipped = count(item, "skipped");
      segment.cause = cause(item);
      out.segments.push_back(std::move(segment));
    }
  }
  return out;
}

ClipRecord clipRecordFromJson(const nlohmann::json& j)
{
  ClipRecord r;
  if (!j.is_object())
    return r;
  r.id = util::jsonStringOr(j, "id", "");
  r.path = util::jsonStringOr(j, "path", "");
  r.thumb = util::jsonStringOr(j, "thumb", "");
  r.game = readOptionalString(j, "game");
  r.createdAt = util::jsonNumberOr(j, "createdAt", 0);
  r.durationMs = util::jsonNumberOr(j, "durationMs", 0);
  r.sizeBytes = util::jsonNumberOr(j, "sizeBytes", 0);
  if (j.contains("width") && j["width"].is_number())
    r.width = static_cast<int>(j["width"].get<double>());
  if (j.contains("height") && j["height"].is_number())
    r.height = static_cast<int>(j["height"].get<double>());
  if (j.contains("fps") && j["fps"].is_number())
    r.fps = j["fps"].get<double>();
  r.protectedClip = util::jsonIntOr(j, "protected", 0);
  r.source = util::jsonStringOr(j, "source", "clip");
  r.importedFrom = readOptionalString(j, "importedFrom");
  if (j.contains("lag") && (j["lag"].is_object() || j["lag"].is_string())) {
    nlohmann::json lag = j["lag"];
    if (lag.is_string()) {
      try {
        lag = nlohmann::json::parse(lag.get<std::string>());
      } catch (...) {
        lag = nlohmann::json();
      }
    }
    if (lag.is_object() && lag.contains("segments") && lag["segments"].is_array())
      r.lag = clipLagInfoFromJson(lag);
  }
  return r;
}

RecordingPriorityStatus recordingPriorityStatusFromJson(const nlohmann::json& j)
{
  RecordingPriorityStatus s;
  if (!j.is_object())
    return s;
  s.enabled = util::jsonBoolOr(j, "enabled", false);
  s.supported = util::jsonBoolOr(j, "supported", false);
  s.installed = util::jsonBoolOr(j, "installed", false);
  s.current = util::jsonBoolOr(j, "current", false);
  s.coreElevated = util::jsonBoolOr(j, "coreElevated", false);
  s.gpuPriority = util::jsonStringOr(j, "gpuPriority", "unknown");
  s.gpuVendor = readOptionalString(j, "gpuVendor");
  if (j.contains("hags") && j["hags"].is_boolean())
    s.hags = j["hags"].get<bool>();
  s.busy = util::jsonBoolOr(j, "busy", false);
  s.message = readOptionalString(j, "message");
  return s;
}

PerfSample perfSampleFromJson(const nlohmann::json& j)
{
  PerfSample s;
  if (!j.is_object())
    return s;
  s.t = util::jsonNumberOr(j, "t", 0);
  s.active = util::jsonBoolOr(j, "active", false);
  s.fps = util::jsonNumberOr(j, "fps", 0);
  s.frameTimeMs = util::jsonNumberOr(j, "frameTimeMs", 0);
  s.rendered = util::jsonNumberOr(j, "rendered", 0);
  s.lagged = util::jsonNumberOr(j, "lagged", 0);
  s.encoded = util::jsonNumberOr(j, "encoded", 0);
  s.skipped = util::jsonNumberOr(j, "skipped", 0);
  s.stalled = util::jsonNumberOr(j, "stalled", 0);
  s.backlogMs = util::jsonNumberOr(j, "backlogMs", 0);
  s.renderLagPct = util::jsonNumberOr(j, "renderLagPct", 0);
  s.lostPct = util::jsonNumberOr(j, "lostPct", 0);
  s.encoderSkipPct = util::jsonNumberOr(j, "encoderSkipPct", 0);
  s.cause = util::jsonStringOr(j, "cause", "ok");
  if (!validCause(s.cause))
    s.cause = "ok";
  if (j.contains("hint") && j["hint"].is_string())
    s.hint = j["hint"].get<std::string>();
  if (j.contains("gpu") && j["gpu"].is_object()) {
    const auto& g = j["gpu"];
    s.gpu.available = util::jsonBoolOr(g, "available", false);
    if (g.contains("engine3d") && g["engine3d"].is_number()) s.gpu.engine3d = g["engine3d"].get<double>();
    if (g.contains("videoEncode") && g["videoEncode"].is_number()) s.gpu.videoEncode = g["videoEncode"].get<double>();
    if (g.contains("copy") && g["copy"].is_number()) s.gpu.copy = g["copy"].get<double>();
    if (g.contains("game3d") && g["game3d"].is_number()) s.gpu.game3d = g["game3d"].get<double>();
    if (g.contains("shard3d") && g["shard3d"].is_number()) s.gpu.shard3d = g["shard3d"].get<double>();
    if (g.contains("shardEncode") && g["shardEncode"].is_number()) s.gpu.shardEncode = g["shardEncode"].get<double>();
    if (g.contains("top3dPid") && g["top3dPid"].is_number()) s.gpu.top3dPid = static_cast<int>(g["top3dPid"].get<double>());
    if (g.contains("top3d") && g["top3d"].is_number()) s.gpu.top3d = g["top3d"].get<double>();
  }
  return s;
}

PerfSession perfSessionFromJson(const nlohmann::json& j)
{
  PerfSession s;
  if (!j.is_object())
    return s;
  s.elevated = util::jsonBoolOr(j, "elevated", false);
  s.launch = util::jsonStringOr(j, "launch", "normal");
  s.gpuPriority = util::jsonStringOr(j, "gpuPriority", "unknown");
  s.processPriority = util::jsonStringOr(j, "processPriority", "");
  if (j.contains("hags") && j["hags"].is_boolean())
    s.hags = j["hags"].get<bool>();
  if (j.contains("adapter") && j["adapter"].is_object()) {
    s.adapterName = util::jsonStringOr(j["adapter"], "name", "");
    s.adapterVendor = util::jsonStringOr(j["adapter"], "vendor", "");
    s.adapterDriver = util::jsonStringOr(j["adapter"], "driver", "");
  }
  if (j.contains("capture") && j["capture"].is_object()) {
    const auto& c = j["capture"];
    s.capture.subject = util::jsonStringOr(c, "subject", "none");
    s.capture.name = util::jsonStringOr(c, "name", "");
    s.capture.pid = util::jsonIntOr(c, "pid", 0);
    s.capture.method = util::jsonStringOr(c, "method", "none");
    s.capture.reason = util::jsonStringOr(c, "reason", "");
    s.capture.hookApi = readOptionalString(c, "hookApi");
    s.capture.hookMode = readOptionalString(c, "hookMode");
    s.capture.hookSize = util::jsonStringOr(c, "hookSize", "");
  }
  if (j.contains("video") && j["video"].is_object()) {
    PerfSessionVideo v;
    const auto& vj = j["video"];
    v.base = util::jsonStringOr(vj, "base", "");
    v.output = util::jsonStringOr(vj, "output", "");
    v.fps = util::jsonIntOr(vj, "fps", 0);
    v.rescaled = util::jsonBoolOr(vj, "rescaled", false);
    v.scale = util::jsonStringOr(vj, "scale", "");
    v.format = util::jsonStringOr(vj, "format", "");
    s.video = v;
  }
  const auto encoderFrom = [](const nlohmann::json& ej) -> std::optional<PerfEncoderPath> {
    if (!ej.is_object())
      return std::nullopt;
    PerfEncoderPath p;
    p.encoder = util::jsonStringOr(ej, "encoder", "");
    p.zeroCopy = util::jsonBoolOr(ej, "zeroCopy", false);
    p.textureCapable = util::jsonBoolOr(ej, "textureCapable", false);
    p.nv12Texture = util::jsonBoolOr(ej, "nv12Texture", false);
    p.gpuScaling = util::jsonBoolOr(ej, "gpuScaling", false);
    p.fellBack = util::jsonBoolOr(ej, "fellBack", false);
    p.reason = util::jsonStringOr(ej, "reason", "");
    if (ej.contains("settings"))
      p.settings = ej["settings"];
    return p;
  };
  if (j.contains("encoders") && j["encoders"].is_object()) {
    if (j["encoders"].contains("replay")) s.replayEncoder = encoderFrom(j["encoders"]["replay"]);
    if (j["encoders"].contains("recording")) s.recordingEncoder = encoderFrom(j["encoders"]["recording"]);
  }
  if (j.contains("gpuCounters") && j["gpuCounters"].is_object()) {
    s.gpuCountersAvailable = util::jsonBoolOr(j["gpuCounters"], "available", false);
    s.gpuCountersError = util::jsonStringOr(j["gpuCounters"], "error", "");
  }
  return s;
}

} // namespace shard::contract
