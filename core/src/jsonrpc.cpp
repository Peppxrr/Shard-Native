#include "jsonrpc.h"

#include "audio_isolation.h"
#include "log.h"
#include "platform/global_shortcuts.h"

#include <algorithm>
#include <atomic>
#include <chrono>

namespace shard {

namespace {

// Canvas ownership follows the visible subject identity. A game keeps its
// identity across session PID changes; switching games or desktop <-> game
// does not.
std::string captureSubjectKey(const CaptureSubject& subject)
{
  switch (subject.kind) {
    case CaptureSubject::Kind::Monitor: return "monitor";
    case CaptureSubject::Kind::Window: return "game:" + subject.name;
    default: return {};
  }
}

} // namespace

Rpc::Rpc(App& app, Config& config, Events& events, SourceManager& sources, EncoderManager& encoders, EncodeHub& hub,
         ReplayRing& ring, Recorder& recorder, GameSystem& games, PerfMonitor& perf)
    : app_(app), config_(config), events_(events), sources_(sources), encoders_(encoders), hub_(hub),
      ring_(ring), recorder_(recorder), games_(games), perf_(perf)
{
}

nlohmann::json Rpc::buildState() const
{
  std::lock_guard<std::recursive_mutex> lock(dispatchMutex_);
  int secs = 0;
  double mb = 0;
  ring_.getStats(secs, mb);

  const auto subj = sources_.subject();
  nlohmann::json subject = {{"kind", "none"}, {"name", nullptr}};
  if (subj.kind == CaptureSubject::Kind::Monitor) {
    subject = {{"kind", "monitor"}, {"name", subj.name}};
  } else if (subj.kind == CaptureSubject::Kind::Window) {
    subject = {{"kind", "game"}, {"name", subj.name}};
  }

  return {
      {"capture", {{"mode", config_.capture.mode}, {"monitor", config_.capture.monitor}, {"subject", subject}}},
      {"video", config_.video.toJson()},
      {"replay", config_.replay.toJson()},
      {"game", config_.game.toJson()},
      {"audio", {{"sources", [this] {
                    nlohmann::json arr = nlohmann::json::array();
                    for (const auto& s : config_.audioSources)
                      arr.push_back(s.toJson());
                    return arr;
                  }()}}},
      {"ring", {{"active", ring_.active()}, {"secondsBuffered", secs}, {"mbUsed", mb}}},
      {"recording", {{"active", recorder_.active()}, {"path", recorder_.currentPath()}}},
      {"foreground",
       {{"exe", games_.currentExe()},
        {"name", games_.currentKnown() ? nlohmann::json(games_.currentName()) : nlohmann::json(nullptr)},
        {"known", games_.currentKnown()},
        {"pid", games_.currentPid()}}},
      {"sessions", games_.sessionsJson()},
      {"storage", {{"limitGb", config_.storageLimitGb}, {"clipsDir", config_.clipsBaseDir}}},
      {"dirs", {{"clips", config_.clipsDir}, {"recordings", config_.recordingsDir}}},
      {"perf", perf_.stateJson()},
      {"version", SHARD_VERSION},
  };
}

std::string Rpc::handle(const std::string& requestText)
{
  std::lock_guard<std::recursive_mutex> lock(dispatchMutex_);
  nlohmann::json req;
  try {
    req = nlohmann::json::parse(requestText);
  } catch (...) {
    return nlohmann::json({{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", -32700}, {"message", "Parse error"}}}})
        .dump();
  }

  if (!req.is_object() || !req.contains("method"))
    return nlohmann::json({{"jsonrpc", "2.0"}, {"id", nullptr},
                           {"error", {{"code", -32600}, {"message", "Invalid Request"}}}})
        .dump();

  const bool isNotification = !req.contains("id");
  nlohmann::json response = nlohmann::json({{"jsonrpc", "2.0"}});
  if (!isNotification)
    response["id"] = req["id"];

  nlohmann::json result;
  try {
    result = dispatch(req);
  } catch (const std::exception& e) {
    if (isNotification)
      return {};
    response["error"] = {{"code", -32603}, {"message", std::string("Internal error: ") + e.what()}};
    return response.dump();
  }

  if (isNotification)
    return {};
  if (result.contains("error")) {
    response["error"] = result["error"];
  } else {
    response["result"] = result.value("result", nlohmann::json(nullptr));
  }
  return response.dump();
}

nlohmann::json Rpc::dispatch(const nlohmann::json& req)
{
  const std::string method = req["method"];
  const nlohmann::json params = req.contains("params") && req["params"].is_object() ? req["params"]
                                                                                     : nlohmann::json::object();

  if (method == "ping")
    return {{"result", {{"pong", true}, {"version", SHARD_VERSION}}}};
  if (method == "config.set")
    return {{"result", methodConfigSet(params)}};
  if (method == "state.get")
    return {{"result", buildState()}};
  if (method == "recording.start")
    return {{"result", methodRecordingStart()}};
  if (method == "recording.stop")
    return {{"result", methodRecordingStop()}};
  if (method == "clip.save") {
    if (!params.contains("durationSec") || !params["durationSec"].is_number())
      return {{"error", {{"code", -32602}, {"message", "clip.save requires durationSec"}}}};
    return {{"result", methodClipSave(params)}};
  }
  if (method == "audio.listDevices")
    return {{"result", sources_.listDevices()}};
  if (method == "capture.listMonitors")
    return {{"result", sources_.listMonitors()}};
  if (method == "video.listEncoders") {
    nlohmann::json encoders = nlohmann::json::array();
    for (const auto& encoder : encoders_.availableVideoEncoders()) {
      encoders.push_back({{"id", encoder.id},
                          {"label", encoder.label},
                          {"codec", encoder.codec},
                          {"vendor", encoder.vendor},
                          {"hardware", encoder.hardware}});
    }
    return {{"result", encoders}};
  }
  // ---- game registry / detection ----
  if (method == "game.listKnown")
    return {{"result", games_.listKnown()}};
  if (method == "game.addKnown") {
    if (!params.contains("exe") || !params.contains("name"))
      return {{"error", {{"code", -32602}, {"message", "game.addKnown requires exe and name"}}}};
    return {{"result", games_.addKnown(params["exe"], params["name"])}};
  }
  if (method == "game.removeKnown") {
    if (!params.contains("exe"))
      return {{"error", {{"code", -32602}, {"message", "game.removeKnown requires exe"}}}};
    return {{"result", games_.removeKnown(params["exe"])}};
  }
  if (method == "game.listGames")
    return {{"result", games_.listGames()}};
  if (method == "game.addUserGame")
    return {{"result", games_.addUserGame(params)}};
  if (method == "game.removeUserGame") {
    if (!params.contains("id"))
      return {{"error", {{"code", -32602}, {"message", "game.removeUserGame requires id"}}}};
    return {{"result", games_.removeUserGame(params["id"])}};
  }
  if (method == "game.removeDiscovered") {
    if (!params.contains("id"))
      return {{"error", {{"code", -32602}, {"message", "game.removeDiscovered requires id"}}}};
    return {{"result", games_.removeDiscovered(params["id"])}};
  }
  if (method == "game.updateUserGame")
    return {{"result", games_.updateUserGame(params)}};
  if (method == "game.ignoreExe") {
    if (!params.contains("exe"))
      return {{"error", {{"code", -32602}, {"message", "game.ignoreExe requires exe"}}}};
    return {{"result", games_.ignoreExe(params["exe"])}};
  }
  if (method == "game.unignoreExe") {
    if (!params.contains("exe"))
      return {{"error", {{"code", -32602}, {"message", "game.unignoreExe requires exe"}}}};
    return {{"result", games_.unignoreExe(params["exe"])}};
  }
  if (method == "game.listIgnored")
    return {{"result", games_.listIgnored()}};
  if (method == "game.sessions")
    return {{"result", games_.sessions()}};
  if (method == "game.detectExplain")
    return {{"result", games_.detectExplain(params)}};
  if (method == "hotkeys.bind") {
    if (!params.contains("bindings") || !params["bindings"].is_array())
      return {{"error", {{"code", -32602}, {"message", "hotkeys.bind requires bindings[]"}}}};
    std::vector<platform::ShortcutBinding> bindings;
    for (const auto& b : params["bindings"]) {
      if (!b.is_object() || !b.contains("id") || !b["id"].is_string() || b["id"].get<std::string>().empty())
        return {{"error", {{"code", -32602}, {"message", "hotkeys.bind: each binding needs an id"}}}};
      bindings.push_back({b["id"].get<std::string>(), b.value("accelerator", std::string()),
                          b.value("description", std::string())});
    }
    const auto bound = platform::bindGlobalShortcuts(bindings);
    nlohmann::json results = nlohmann::json::array();
    for (const auto& item : bound.results) {
      nlohmann::json entry = {{"id", item.id}, {"ok", item.ok}};
      if (!item.ok)
        entry["error"] = item.error;
      results.push_back(std::move(entry));
    }
    return {{"result", {{"supported", bound.supported}, {"results", std::move(results)}}}};
  }
  if (method == "shutdown") {
    markShutdown();
    return {{"result", true}};
  }

  return {{"error", {{"code", -32601}, {"message", "Method not found: " + method}}}};
}

nlohmann::json Rpc::methodConfigSet(const nlohmann::json& params)
{
  const bool monitorChanged =
      params.contains("capture") && params["capture"].contains("monitor") &&
      params["capture"]["monitor"].is_number_integer() &&
      params["capture"]["monitor"].get<int>() != config_.capture.monitor;
  const auto oldAudioTracks = audioTrackTitles(config_.audioSources);
  // Detect resolution/fps changes before applying (they need obs_reset_video).
  bool resChanged = false;
  bool encodingChanged = false;
  if (params.contains("video")) {
    const auto& v = params["video"];
    const auto& cur = config_.video;
    int oldW = 0, oldH = 0, oldFps = 0, oldBr = 0;
    EncoderManager(config_).effectiveVideoParams(app_.baseWidth(), app_.baseHeight(), oldW, oldH, oldFps, oldBr);
    VideoSettings next = cur;
    next.applyPartial(v);
    Config nextConfig = config_;
    nextConfig.video = next;
    int newW = 0, newH = 0, newFps = 0, newBr = 0;
    EncoderManager(nextConfig).effectiveVideoParams(app_.baseWidth(), app_.baseHeight(), newW, newH, newFps, newBr);
    resChanged = (oldW != newW) || (oldH != newH) || (oldFps != newFps);
    // Only what changes the encoded video is worth emptying the replay buffer
    // and splitting a recording for. The x264 preset means nothing to NVENC,
    // nor a custom bitrate to the "high" preset.
    const auto path = hub_.path();
    const std::string before = path ? path->encoderId : encoders_.videoEncoderCandidates(cur.encoder, oldW, oldH).front();
    const std::string after = encoders_.videoEncoderCandidates(next.encoder, newW, newH).front();
    encodingChanged = oldBr != newBr || before != after ||
                      (after == "obs_x264" && cur.x264Preset != next.x264Preset);
  }

  auto touched = config_.applyPartial(params);
  // Clips name their audio streams by row. Adding, removing, reordering or
  // swapping a row's device moves sources between tracks, so already buffered
  // packets would carry the wrong names.
  const bool audioTrackLayoutChanged = audioTrackTitles(config_.audioSources) != oldAudioTracks;
  config_.save();
  const bool fullRestart = resChanged || monitorChanged;
  if (fullRestart)
    restartVideoPipeline();

  for (const auto& key : touched) {
    if (key == "capture") {
      if (!fullRestart)
        sources_.applyVideoSource();
      // A concrete monitor/game subject is capture-active while its backend
      // acquires the first frame.
      if (sources_.subject().kind != CaptureSubject::Kind::None)
        ring_.start();
    } else if (key == "audio") {
      if (!fullRestart) {
        // A file names its tracks once. What is written under the old names has
        // to end before sources move to other tracks. If it does not, they stay
        // where they are until the next encode session.
        if (!audioTrackLayoutChanged || restartCaptureOutputs())
          sources_.applyAudioSources();
      }
    } else if (key == "video") {
      if (!fullRestart && encodingChanged)
        restartCaptureOutputs();
    } else if (key == "replay") {
      ring_.updateCaps();
    } else if (key == "game") {
      ring_.setStopDelay(config_.game.graceSeconds);
      games_.onConfigChanged();
    }
  }

  return {{"applied", touched}, {"state", buildState()}};
}

bool Rpc::restartCaptureOutputs()
{
  // The ring and the recorder share one encoder session. Both must let go of it
  // before new settings can apply.
  auto recordingLock = recorder_.lockLifecycle();
  const bool wasRecording = recordingWanted();
  if (!recorder_.prepareVideoReset()) {
    events_.emit("error", {{"code", "ENCODER_FAIL"}, {"message", "Recording did not stop in time to apply the new settings"}});
    return false;
  }
  // In game-only mode without a game there is nothing to buffer.
  if (ring_.active() || sources_.subject().kind != CaptureSubject::Kind::None)
    ring_.restart();
  if (wasRecording)
    recorder_.start();
  return true;
}

bool Rpc::recordingWanted() const
{
  return recorder_.recording() || recorder_.interruption() != Recorder::Interruption::None;
}

void Rpc::continueRecordingAfterPause()
{
  if (recorder_.interruption() != Recorder::Interruption::Pause || recorder_.active() || app_.graphicsLost())
    return;
  const uint64_t now = duration_ms_now();
  if (now - lastContinueMs_ < 2000)
    return;
  lastContinueMs_ = now;
  logFormat("[recording][info] the PC was asleep; recording goes on in a new file");
  recorder_.start();
}

void Rpc::restartVideoPipeline()
{
  preservedCaptureSize_ = {};
  canvasOwner_.reset();

  // Resolution/fps/monitor changes need obs_reset_video, which requires every
  // output and source stopped and released. Stop the watchdog first so its
  // activity callback cannot restart the ring during the reset.
  const auto captureSize = sources_.subject().kind == CaptureSubject::Kind::Window
                               ? sources_.captureSize()
                               : CaptureSize{};
  const CaptureSize previousCanvas{app_.baseWidth(), app_.baseHeight()};
  sources_.stopWatchdog();
  auto recordingLock = recorder_.lockLifecycle();
  const bool wasRecording = recordingWanted();
  if (!recorder_.prepareVideoReset()) {
    sources_.startWatchdog();
    events_.emit("error", {{"code", "CAPTURE_INIT_FAILED"}, {"message", "Recording did not stop in time to resize video"}});
    return;
  }
  const bool wasBuffering = ring_.active();
  ring_.stop();
  sources_.releaseAll();

  if (!app_.resetVideo(captureSize.width, captureSize.height)) {
    events_.emit("error", {{"code", "CAPTURE_INIT_FAILED"}, {"message", app_.lastError()}});
    // A failed automatic reset must not permanently stop capture monitoring.
    const bool restored = app_.resetVideo(previousCanvas.width, previousCanvas.height);
    logFormat("[capture-pipeline][warn] reset_failed previous_canvas_restored=%s error=\"%s\"\n",
              restored ? "true" : "false", app_.lastError().c_str());
  }

  sources_.applyVideoSource();
  sources_.applyAudioSources();
  // A device that is still gone was reported above; the watchdog asks again.
  const bool buffer = wasBuffering || sources_.subject().kind != CaptureSubject::Kind::None;
  const bool ringStarted = buffer && !app_.graphicsLost() && ring_.start();
  if (buffer && !ringStarted && !app_.graphicsLost())
    events_.emit("error", {{"code", "ENCODER_FAIL"}, {"message", "Replay ring failed to restart"}});
  if (wasRecording && !app_.graphicsLost())
    recorder_.start();
  sources_.startWatchdog();
  logFormat("[capture-pipeline][info] video_mix_available=%s replay_started=%s recording_resumed=%s\n",
            app_.graphicsLost() ? "false" : "true", ringStarted ? "true" : "false",
            wasRecording && recorder_.active() ? "true" : "false");
}

void Rpc::updateCaptureGeometry()
{
  std::lock_guard<std::recursive_mutex> lock(dispatchMutex_);
  if (shutdownRequested())
    return;
  if (sources_.consumeVideoRecoveryRequest()) {
    // SourceManager has exhausted conservative source/scene recovery. This
    // thread owns output lifecycle and can safely join the watchdog first.
    restartVideoPipeline();
    captureSizeStability_.reset();
    return;
  }
  // Sources hold on to the device they were made with, so a lost one is only
  // replaced by the full restart above.
  if (app_.graphicsLost())
    return;
  continueRecordingAfterPause();
  const auto subject = sources_.subject();
  const std::string subjectKey = captureSubjectKey(subject);
  if (subjectKey != lastSubjectKey_) {
    // The 1.5 s stability gate applies to the new subject's own geometry.
    lastSubjectKey_ = subjectKey;
    captureSizeStability_.reset();
    preservedCaptureSize_ = {};
  }
  const bool ownsCanvas = canvasOwner_.update(subjectKey, ring_.active());
  const auto size = sources_.captureSize();
  const bool sizeStable = captureSizeStability_.ready(size, duration_ms_now());
  if (!size.valid() || (size.width == app_.baseWidth() && size.height == app_.baseHeight())) {
    preservedCaptureSize_ = {};
    return;
  }
  if (!sizeStable)
    return;
  if (!ownsCanvas) {
    // A swap must not discard the buffered history of the previous subject.
    if (size != preservedCaptureSize_) {
      logFormat("[capture-geometry][info] source=%ux%u canvas=%ux%u subject=\"%s\" canvas_subject=\"%s\" replay_preserved=true reason=subject_switch\n",
                size.width, size.height, app_.baseWidth(), app_.baseHeight(), subjectKey.c_str(),
                canvasOwner_.owner().c_str());
      preservedCaptureSize_ = size;
    }
    return;
  }

  int width = 0, height = 0, fps = 0, bitrate = 0;
  encoders_.effectiveVideoParams(size.width, size.height, width, height, fps, bitrate);
  App::VideoInfo current{};
  if (app_.videoInfo(current) && captureCanPreserveVideo(size,
      {app_.baseWidth(), app_.baseHeight()}, {uint32_t(width), uint32_t(height)},
      {current.outputWidth, current.outputHeight}, uint32_t(fps), current.fpsNum, current.fpsDen)) {
    // Live scene transforms can absorb the source resize without discarding
    // replay packets or splitting a recording.
    if (size != preservedCaptureSize_) {
      logFormat("[capture-geometry][info] source=%ux%u canvas=%ux%u output=%ux%u fps=%u/%u replay_preserved=true reason=compatible_source_resize\n",
                size.width, size.height, app_.baseWidth(), app_.baseHeight(),
                current.outputWidth, current.outputHeight, current.fpsNum, current.fpsDen);
      preservedCaptureSize_ = size;
    }
    return;
  }
  preservedCaptureSize_ = {};
  logFormat("[capture-geometry][info] source=%ux%u previous_canvas=%ux%u previous_output=%ux%u output=%dx%d fps=%d replay_preserved=false reason=video_format_or_aspect_change\n",
            size.width, size.height, app_.baseWidth(), app_.baseHeight(),
            current.outputWidth, current.outputHeight, width, height, fps);

  sources_.stopWatchdog();
  auto recordingLock = recorder_.lockLifecycle();
  const bool wasRecording = recordingWanted();
  if (!recorder_.prepareVideoReset()) {
    sources_.startWatchdog();
    captureSizeStability_.reset();
    events_.emit("error", {{"code", "CAPTURE_INIT_FAILED"}, {"message", "Recording did not stop in time to resize capture"}});
    return;
  }
  ring_.stop();
  // OBS retains its graphics device and live sources when resetting video.
  const bool resized = sources_.resizeCanvas(size);
  if (!resized)
    events_.emit("error", {{"code", "CAPTURE_INIT_FAILED"}, {"message", app_.lastError()}});
  const bool started = ring_.start();
  if (wasRecording && started)
    recorder_.start();
  sources_.startWatchdog();
  captureSizeStability_.reset();
  logFormat("capture: canvas %ux%u, resized=%s; replay buffer restarted%s\n",
            size.width, size.height, resized ? "true" : "false",
            wasRecording ? ", recording continued in new file" : "");
}

nlohmann::json Rpc::methodRecordingStart()
{
  bool ok = recorder_.start();
  return {{"ok", ok}, {"active", recorder_.active()}};
}

nlohmann::json Rpc::methodRecordingStop()
{
  recorder_.stop();
  return {{"ok", true}, {"active", recorder_.active()}};
}

nlohmann::json Rpc::methodClipSave(const nlohmann::json& params)
{
  int durationSec = params["durationSec"];
  if (durationSec < 0)
    durationSec = 0;
  const uint64_t request = ring_.save(durationSec);
  nlohmann::json result = {{"ok", request != 0}, {"queued", request != 0}};
  if (request)
    result["request"] = request;
  return result;
}

} // namespace shard
