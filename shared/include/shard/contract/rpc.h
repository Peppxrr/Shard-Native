// Shard cross-language contract: RPC methods, events, and shared data shapes.
// Ported from app/src/shared/contracts.ts. JSON field names match the old
// TypeScript exactly so the core's JSON-RPC wire format stays compatible.
#pragma once

#include "shard/contract/settings.h"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace shard::contract {

// ---------------------------------------------------------------------------
// RPC (mirrors core/src/jsonrpc.cpp dispatch)
// ---------------------------------------------------------------------------

inline constexpr const char* kRpcMethodNames[] = {
    "config.set",
    "state.get",
    "recording.start",
    "recording.stop",
    "clip.save",
    "audio.listDevices",
    "capture.listMonitors",
    "video.listEncoders",
    "game.listKnown",
    "game.addKnown",
    "game.removeKnown",
    "game.listGames",
    "game.addUserGame",
    "game.removeUserGame",
    "game.removeDiscovered",
    "game.updateUserGame",
    "game.ignoreExe",
    "game.unignoreExe",
    "game.listIgnored",
    "game.sessions",
    "game.detectExplain",
    "hotkeys.bind",
    "shutdown",
    // Liveness check.
    "ping",
};

bool isKnownRpcMethod(const std::string& method);

struct RpcRequest {
  std::string jsonrpc = "2.0";
  nlohmann::json id; // null/absent for notifications
  std::string method;
  nlohmann::json params = nlohmann::json::object();
  bool hasId = false;
};

// Parses a raw JSON-RPC request. Throws std::runtime_error with the standard
// parse/invalid-request message used by the core server.
RpcRequest parseRpcRequest(const std::string& text);

// Builds a JSON-RPC 2.0 response envelope (with result or error).
nlohmann::json rpcResult(const nlohmann::json& id, const nlohmann::json& result);
nlohmann::json rpcError(const nlohmann::json& id, int code, const std::string& message);
nlohmann::json rpcNotification(const std::string& method, const nlohmann::json& params);

// hotkeys.bind
struct HotkeyBinding {
  std::string id;
  std::string accelerator;
  std::string description;
};
struct HotkeyBindParams {
  std::vector<HotkeyBinding> bindings;
};
struct HotkeyBindResultItem {
  std::string id;
  bool ok = false;
  std::string error;
};
struct HotkeyBindResult {
  bool supported = false;
  std::vector<HotkeyBindResultItem> results;
};

// Games
struct LauncherRef {
  std::string type;
  std::string id;
};
struct GameInfo {
  std::string id;
  std::string name;
  std::string source = "discovered"; // discovered | user
  std::vector<std::string> executables;
  std::vector<std::string> installPaths;
  std::vector<LauncherRef> launchers;
  bool enabled = true;
  bool stale = false;
  bool emulator = false;
  std::optional<std::string> productType;     // game | software | tool | dlc | unknown
  std::optional<std::string> classification;  // confirmed-game | confirmed-non-game | unknown
};
struct GameSessionInfo {
  std::string gameId;
  std::string name;
  std::string exe;
  int pid = 0;
  std::vector<int> pids;
  double startMs = 0;
  double confidence = 0;
  std::optional<std::string> launcher; // null when none
  bool emulator = false;
  bool primary = false;
  std::string path;
  std::optional<bool> elevated; // null = unknown / Linux
};
struct GameIconRequest {
  std::string id;
  std::string name;
  std::vector<std::string> executables;
  std::vector<std::string> installPaths;
  std::vector<LauncherRef> launchers;
  std::optional<std::string> path;
};
struct DetectionReason {
  std::string signal;
  int delta = 0;
  std::string note;
};
struct DetectionExplain {
  std::string exe;
  int pid = 0;
  int score = 0;
  std::string decision; // DETECTED | CANDIDATE | IGNORED
  std::optional<std::string> gameId;
  std::optional<std::string> gameName;
  std::vector<DetectionReason> reasons;
};

// Frame pacing diagnostics
struct PerfGpuSample {
  bool available = false;
  std::optional<double> engine3d;
  std::optional<double> videoEncode;
  std::optional<double> copy;
  std::optional<double> game3d; // null when capturing the desktop
  std::optional<double> shard3d;
  std::optional<double> shardEncode;
  std::optional<int> top3dPid;
  std::optional<double> top3d;
};
struct PerfSample {
  double t = 0; // epoch ms
  bool active = false;
  double fps = 0;
  double frameTimeMs = 0;
  double rendered = 0;
  double lagged = 0;
  double encoded = 0;
  double skipped = 0;
  double stalled = 0;
  double backlogMs = 0;
  double renderLagPct = 0;
  double lostPct = 0;
  double encoderSkipPct = 0;
  PerfGpuSample gpu;
  std::string cause = "ok"; // ok | gpu_starved | render_stall | encoder_overloaded
  std::optional<std::string> hint;
};
struct PerfEncoderPath {
  std::string encoder;
  bool zeroCopy = false;
  bool textureCapable = false;
  bool nv12Texture = false;
  bool gpuScaling = false;
  bool fellBack = false;
  std::string reason;
  nlohmann::json settings = nullptr;
};
struct PerfSessionCapture {
  std::string subject = "none"; // monitor | game | none
  std::string name;
  int pid = 0;
  std::string method = "none";
  std::string reason;
  std::optional<std::string> hookApi;
  std::optional<std::string> hookMode; // shared_texture | shared_memory
  std::string hookSize;
};
struct PerfSessionVideo {
  std::string base;
  std::string output;
  int fps = 0;
  bool rescaled = false;
  std::string scale;
  std::string format;
};
struct PerfSession {
  bool elevated = false;
  std::string launch = "normal"; // normal | task
  std::string gpuPriority = "unknown"; // set | failed | unknown
  std::string processPriority;
  std::optional<bool> hags;
  std::string adapterName;
  std::string adapterVendor;
  std::string adapterDriver;
  PerfSessionCapture capture;
  std::optional<PerfSessionVideo> video;
  std::optional<PerfEncoderPath> replayEncoder;
  std::optional<PerfEncoderPath> recordingEncoder;
  bool gpuCountersAvailable = false;
  std::string gpuCountersError;
};
struct ClipLagSegment {
  double start = 0;
  double end = 0;
  double lagged = 0;
  double skipped = 0;
  std::string cause = "ok";
};
struct ClipLagInfo {
  double frames = 0;
  double lagged = 0;
  double skipped = 0;
  std::string cause = "ok";
  std::vector<ClipLagSegment> segments;
};
struct RecordingPriorityStatus {
  bool enabled = false;
  bool supported = false; // Windows with a core that has the priority launcher
  bool installed = false;
  bool current = false;
  bool coreElevated = false;
  std::string gpuPriority = "unknown"; // set | failed | unknown
  std::optional<std::string> gpuVendor; // null = no core reported yet
  std::optional<bool> hags;
  bool busy = false;
  std::optional<std::string> message;
};
struct AudioDeviceInfo {
  std::string id;
  std::string name;
  bool isInput = false;
  bool isVoicemeeter = false;
};
struct MonitorInfo {
  int index = 0;
  std::optional<std::string> id;
  std::string name;
  uint32_t width = 0;
  uint32_t height = 0;
  bool primary = false;
};
struct CoreState {
  CaptureSettings capture;
  std::string captureSubjectKind = "none"; // monitor | game | none
  std::optional<std::string> captureSubjectName;
  VideoSettings video;
  ReplaySettings replay;
  GameSettings game;
  std::vector<AudioSourceConfig> audioSources;
  bool ringActive = false;
  double ringSecondsBuffered = 0;
  double ringMbUsed = 0;
  bool recordingActive = false;
  std::string recordingPath;
  std::string foregroundExe;
  std::optional<std::string> foregroundName;
  bool foregroundKnown = false;
  int foregroundPid = 0;
  std::vector<GameSessionInfo> sessions;
  double storageLimitGb = 0;
  std::string storageClipsDir;
  std::string dirsClips;
  std::string dirsRecordings;
  std::optional<PerfSession> perfSession;
  std::optional<PerfSample> perfLatest;
  std::string version;
};

// Core events
enum class CoreEventType {
  Ready,
  GameChanged,
  GameSession,
  ClipQueued,
  ClipSaved,
  ClipDropped,
  RecordingState,
  RingStats,
  PerfStats,
  Error,
  CaptureSubject,
  HotkeyPressed,
  CaptureMethod,
};
const char* coreEventName(CoreEventType type);
std::optional<CoreEventType> coreEventFromName(const std::string& name);
struct CoreEvent {
  CoreEventType type = CoreEventType::Ready;
  nlohmann::json params = nlohmann::json::object();
};

// ---------------------------------------------------------------------------
// Library (renderer <-> main IPC)
// ---------------------------------------------------------------------------

struct ClipRecord {
  std::string id;
  std::string path;
  std::string thumb;
  std::optional<std::string> game;
  double createdAt = 0;
  double durationMs = 0;
  double sizeBytes = 0;
  std::optional<int> width;
  std::optional<int> height;
  std::optional<double> fps;
  int protectedClip = 0; // JSON key: "protected"
  std::string source = "clip"; // clip | recording | edited
  std::optional<std::string> importedFrom; // "medal"
  std::optional<ClipLagInfo> lag;
};

struct LibraryImportResult {
  bool cancelled = false;
  int imported = 0;
  int skipped = 0;
  std::vector<std::string> errors;
};
struct LibraryImportProgress {
  int completed = 0;
  int total = 0;
  std::string currentName;
};
struct AudioTrackInfo {
  int streamIndex = 0;
  int audioIndex = 0;
  std::string codec;
  std::string name;
  std::string kind; // input | output | process | mix | unknown
  int channels = 0;
  int sampleRate = 0;
  int bitRate = 0;
};
struct WaveformData {
  double duration = 0;
  std::vector<double> peaks;
};
struct EditorTimelineClip {
  double timelineStart = 0;
  double sourceStart = 0;
  double sourceEnd = 0;
};
struct EditorAudioTrack {
  int streamIndex = 0;
  std::string name;
  bool included = true;
  bool muted = false;
  double volume = 1;
  std::vector<EditorTimelineClip> clips;
};
struct EditorExportProject {
  std::vector<EditorTimelineClip> videoClips;
  std::vector<EditorAudioTrack> audioTracks;
};
struct ExportResult {
  std::string path;
  double sizeMb = 0;
  bool overTarget = false;
};
struct ExportProgress {
  std::string clipId;
  std::string phase;
  double percent = 0;
  std::optional<double> elapsedSec;
  std::optional<double> totalSec;
  std::optional<bool> done;
  std::optional<std::string> error;
  std::optional<ExportResult> result;
};
struct DevConsoleLine {
  std::optional<int64_t> id;
  double t = 0; // epoch ms
  std::string level; // core | app | rpc | event | updates
  std::string text;
  std::optional<std::string> severity; // debug | info | warn | error
  std::optional<std::string> stream;   // stdout | stderr
};

struct UpdateProgress {
  double percent = 0;
  double transferred = 0;
  double total = 0;
  double bytesPerSecond = 0;
};
struct UpdateState {
  int64_t revision = 0;
  std::string status = "disabled"; // disabled|idle|checking|available|up-to-date|downloading|downloaded|installing|error
  std::string mode = "disabled";   // installed | portable | disabled
  std::string currentVersion;
  std::optional<std::string> version;
  std::optional<std::string> releaseNotes;
  std::optional<UpdateProgress> progress;
  std::optional<std::string> message;
  std::optional<std::string> retry; // check | download | install
  std::optional<bool> dismissed;
  std::optional<bool> installOnNextLaunch;
  std::optional<double> lastCheckedAt;
  std::optional<std::string> downloadKind; // changes | full
};

// JSON conversion helpers (wire format identical to contracts.ts).
nlohmann::json toJson(const LauncherRef& v);
nlohmann::json toJson(const GameInfo& v);
nlohmann::json toJson(const GameSessionInfo& v);
nlohmann::json toJson(const DetectionReason& v);
nlohmann::json toJson(const DetectionExplain& v);
nlohmann::json toJson(const PerfGpuSample& v);
nlohmann::json toJson(const PerfSample& v);
nlohmann::json toJson(const ClipLagSegment& v);
nlohmann::json toJson(const ClipLagInfo& v);
nlohmann::json toJson(const RecordingPriorityStatus& v);
nlohmann::json toJson(const AudioDeviceInfo& v);
nlohmann::json toJson(const MonitorInfo& v);
nlohmann::json toJson(const ClipRecord& v);
nlohmann::json toJson(const CoreState& v);
nlohmann::json toJson(const DevConsoleLine& v);
nlohmann::json toJson(const UpdateState& v);

ClipRecord clipRecordFromJson(const nlohmann::json& j);
RecordingPriorityStatus recordingPriorityStatusFromJson(const nlohmann::json& j);
PerfSample perfSampleFromJson(const nlohmann::json& j);
PerfSession perfSessionFromJson(const nlohmann::json& j);
ClipLagInfo clipLagInfoFromJson(const nlohmann::json& j);

} // namespace shard::contract
