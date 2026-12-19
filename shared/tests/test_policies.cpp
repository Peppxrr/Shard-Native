#include "test_util.h"

#include "shard/contract/events.h"
#include "shard/contract/rpc.h"
#include "shard/contract/settings.h"
#include "shard/policy/clip_saves.h"
#include "shard/policy/recording_priority.h"
#include "shard/policy/replay_policy.h"
#include "shard/policy/storage_policy.h"
#include "shard/util/duration.h"

#include <cmath>

using namespace shard::contract;
using namespace shard::policy;
using namespace shard::util;

namespace shardtest {

void runPolicyTests()
{
  // ---- Duration parsing (ported from app/scripts/test-replay-settings.mjs) ----
  const std::pair<std::string, int64_t> validDurations[] = {
      {"30s", 30},       {"30sec", 30},     {"30 seconds", 30}, {"5m", 300},      {"5min", 300},
      {"5 Minutes", 300}, {"1h 30m", 5400}, {"1m30s", 90},      {"1.5m", 90},     {"90", 90},
      {"1:30", 90},      {"1:02:03", 3723}, {" 2H ", 7200},      {"0", 0},         {"0.5m", 30},
  };
  for (const auto& [input, expected] : validDurations) {
    const auto parsed = parseDuration(input);
    if (!parsed)
      reportFailure(__FILE__, __LINE__, "parseDuration failed for \"" + input + "\"");
    else
      checkEq(*parsed, expected, input.c_str(), "seconds", __FILE__, __LINE__);
  }
  for (const char* bad : {"", "soon", "5x", "1:75", "m5", "5m-", "1:2:3:4"}) {
    const auto parsed = parseDuration(bad);
    check(!parsed.has_value(), "parseDuration should reject invalid input", __FILE__, __LINE__);
  }
  CHECK_EQ(formatDuration(300), std::string("5m"));
  CHECK_EQ(formatDuration(90), std::string("1m 30s"));
  CHECK_EQ(formatDuration(3605), std::string("1h 5s"));
  CHECK_EQ(formatDuration(3725, true), std::string("1h 2m"));
  CHECK_EQ(formatDuration(0), std::string("0s"));
  CHECK_EQ(formatDurationLong(61), std::string("1 minute 1 second"));
  CHECK_EQ(formatDurationLong(3601), std::string("1 hour 1 second"));

  // ---- Replay policy (ported from test-replay-settings.mjs) ----
  const Settings initial = makeDefaultSettings();
  Settings next = reconcileReplaySettings(
      [&] {
        Settings s = initial;
        s.replay.maxSeconds = 300;
        s.replay.maxMb = 256;
        s.hotkeys = {{"long", "Save", "F8", "save_clip", 600.0, std::nullopt}};
        return s;
      }(),
      std::nullopt);
  CHECK_EQ(next.replay.maxSeconds, 600.0);
  CHECK_EQ(next.replay.maxMb, replayMemoryMb(next, 600));

  Settings expandedIn = next;
  expandedIn.replay.maxSeconds = 1200;
  const Settings expanded = reconcileReplaySettings(expandedIn, next);
  CHECK_EQ(expanded.replay.maxMb, replayMemoryMb(expanded, 1200));

  Settings reducedIn = expanded;
  reducedIn.replay.maxMb = 1024;
  const Settings reduced = reconcileReplaySettings(reducedIn, expanded);
  CHECK(reduced.replay.maxSeconds >= 600 && reduced.replay.maxSeconds < 1200);
  CHECK_EQ(reduced.replay.maxMb, 1024.0);

  Settings lowMemIn = expanded;
  lowMemIn.replay.maxMb = 256;
  const Settings lowMem = reconcileReplaySettings(lowMemIn, expanded);
  CHECK_EQ(lowMem.replay.maxSeconds, 600.0);
  CHECK_EQ(lowMem.replay.maxMb, replayMemoryMb(lowMem, 600));

  Settings noKeys = lowMem;
  noKeys.hotkeys = {{"a", "A", "", "save_clip", 3600.0, std::nullopt},
                    {"b", "B", "F8", "toggle_record", 3600.0, std::nullopt}};
  CHECK_EQ(replayHotkeyMinimum(noKeys), 30.0);

  Settings highIn = lowMem;
  highIn.video.preset = "high";
  const Settings high = reconcileReplaySettings(highIn, lowMem);
  CHECK_EQ(high.replay.maxSeconds, 600.0);
  CHECK(high.replay.maxMb > lowMem.replay.maxMb);

  Settings rowsIn = high;
  rowsIn.audioSources.assign(13, AudioSourceConfig{});
  const Settings withRows = reconcileReplaySettings(rowsIn, high);
  CHECK(withRows.replay.maxMb > high.replay.maxMb);
  // Every source with a track of its own counts, those that share one do not.
  Settings allTracks = withRows, oneLess = withRows;
  allTracks.audioSources.resize(kMaxAudioSources);
  oneLess.audioSources.resize(kMaxAudioSources - 1);
  CHECK_EQ(replayMemoryMb(withRows, 600), replayMemoryMb(allTracks, 600));
  CHECK(replayMemoryMb(oneLess, 600) < replayMemoryMb(allTracks, 600));

  Settings grace301In = next;
  grace301In.game.graceSeconds = 301;
  CHECK_EQ(reconcileReplaySettings(grace301In, next).game.graceSeconds, 301.0);
  Settings grace0In = next;
  grace0In.game.graceSeconds = 0;
  CHECK_EQ(reconcileReplaySettings(grace0In, next).game.graceSeconds, 0.0);
  CHECK(toJson(reconcileReplaySettings(next, std::nullopt)) == toJson(next));
  CHECK_EQ(initial.game.graceSeconds, 15.0);

  // ---- Storage policy pure checks ----
  StorageSettings storage;
  storage.limitGb = 20;
  CHECK_EQ(largeVideoBytes(storage), 20.0 * kGib * 0.25);
  ClipRecord clip;
  clip.id = "x";
  clip.source = "clip";
  clip.sizeBytes = 100;
  CHECK(isAutoManagedClip(clip, storage));
  clip.protectedClip = 1;
  CHECK(!isAutoManagedClip(clip, storage));
  clip.protectedClip = 0;
  clip.source = "recording";
  CHECK(!isAutoManagedClip(clip, storage));
  clip.source = "edited";
  CHECK(!isAutoManagedClip(clip, storage));
  storage.deleteEdited = true;
  CHECK(isAutoManagedClip(clip, storage));
  storage.deleteEdited = false;
  clip.source = "clip";
  clip.sizeBytes = 5.0 * kGib; // >= quarter of 20GB
  CHECK(!isAutoManagedClip(clip, storage));

  // ---- ClipSaveTracker (ported from shared/clip-saves.ts behavior) ----
  ClipSaveTracker tracker;
  CHECK_EQ(tracker.size(), size_t(0));
  CHECK(tracker.apply("clip.queued", nlohmann::json{{"request", 1}}));
  CHECK_EQ(tracker.size(), size_t(1));
  // A terminal event arriving before the clip.save reply is remembered.
  CHECK(tracker.apply("clip.saved", nlohmann::json{{"request", 1}}));
  CHECK_EQ(tracker.size(), size_t(0));
  tracker.queued(nlohmann::json(1));
  CHECK_EQ(tracker.size(), size_t(0));
  tracker.queued(nlohmann::json(2));
  tracker.queued(nlohmann::json(2));
  CHECK_EQ(tracker.size(), size_t(1));
  CHECK(tracker.apply("clip.dropped", nlohmann::json{{"request", 2}}));
  CHECK_EQ(tracker.size(), size_t(0));
  tracker.queued(nlohmann::json(3));
  CHECK(tracker.apply("error", nlohmann::json{{"code", "X"}, {"message", "m"}, {"request", 3}}));
  CHECK_EQ(tracker.size(), size_t(0));
  CHECK(!tracker.apply("error", nlohmann::json{{"message", "no request"}}));
  CHECK(!tracker.apply("ring.stats", nlohmann::json::object()));
  tracker.queued(nlohmann::json(9));
  CHECK(tracker.apply("ready", nlohmann::json::object()));
  CHECK_EQ(tracker.size(), size_t(0));
  tracker.queued(nlohmann::json("not-a-number"));
  CHECK_EQ(tracker.size(), size_t(0));

  // ---- Recording priority effect (ported from shared/recording-priority.ts) ----
  CHECK_EQ(recordingPriorityEffect(std::nullopt).state, std::string("loading"));
  RecordingPriorityStatus st;
  st.supported = false;
  CHECK_EQ(recordingPriorityEffect(st).state, std::string("unsupported"));
  st.supported = true;
  st.busy = true;
  CHECK_EQ(recordingPriorityEffect(st).state, std::string("busy"));
  st.busy = false;
  st.enabled = false;
  CHECK_EQ(recordingPriorityEffect(st).state, std::string("off"));
  st.enabled = true;
  st.coreElevated = true;
  st.gpuPriority = "set";
  CHECK_EQ(recordingPriorityEffect(st).state, std::string("active"));
  st.gpuPriority = "failed";
  auto effect = recordingPriorityEffect(st);
  CHECK_EQ(effect.state, std::string("inactive"));
  CHECK_EQ(effect.problem.value_or(""), std::string("gpu_priority_failed"));
  st.gpuPriority = "unknown";
  st.gpuVendor = "intel";
  CHECK_EQ(recordingPriorityEffect(st).problem.value_or(""), std::string("gpu_priority_unsupported"));
  st.gpuVendor = "nvidia";
  CHECK_EQ(recordingPriorityEffect(st).problem.value_or(""), std::string("gpu_priority_unknown"));
  st.coreElevated = false;
  st.installed = false;
  CHECK_EQ(recordingPriorityEffect(st).problem.value_or(""), std::string("not_installed"));
  st.installed = true;
  st.current = false;
  CHECK_EQ(recordingPriorityEffect(st).problem.value_or(""), std::string("task_stale"));
  st.current = true;
  CHECK_EQ(recordingPriorityEffect(st).problem.value_or(""), std::string("core_not_elevated"));
  st.gpuVendor = std::nullopt;
  CHECK(!recordingPriorityEffect(st).problem.has_value());
  CHECK(recordingPriorityProblemText("gpu_priority_unsupported").find("Intel") != std::string::npos);
  st.hags = true;
  st.gpuVendor = "amd";
  CHECK(recordingPriorityLimitedByHags(st));
  st.gpuVendor = "intel";
  CHECK(!recordingPriorityLimitedByHags(st));

  st.coreElevated = true;
  st.gpuPriority = "set";
  st.gpuVendor = "nvidia";
  PerfSession session;
  session.elevated = true;
  session.launch = "task";
  session.gpuPriority = "set";
  session.processPriority = "normal";
  session.hags = false;
  session.adapterVendor = "nvidia";
  session.capture.method = "game_capture";
  PerfEncoderPath enc;
  enc.encoder = "obs_nvenc_h264_tex";
  enc.zeroCopy = true;
  session.replayEncoder = enc;
  PerfSample sample;
  sample.backlogMs = 12;
  sample.cause = "ok";
  sample.gpu.available = true;
  sample.gpu.engine3d = 42;
  const auto diag = recordingPriorityDiagnostics(st, "task", session, sample);
  CHECK_EQ(diag["effective"].get<std::string>(), std::string("active"));
  CHECK_EQ(diag["launchMode"].get<std::string>(), std::string("task"));
  CHECK_EQ(diag["coreElevated"].get<bool>(), true);
  CHECK_EQ(diag["encoder"].get<std::string>(), std::string("obs_nvenc_h264_tex"));
  CHECK_EQ(diag["zeroCopy"].get<bool>(), true);
  CHECK_EQ(diag["gpu3dPct"].get<double>(), 42.0);
  CHECK(diag["problem"].is_null());
  CHECK(diag["problemText"].is_null());
}

} // namespace shardtest
