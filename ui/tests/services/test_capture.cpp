// What the Capture page shows for the core's events.
#include "tests.h"

#include "services/capture_model.h"
#include "services/core_messages.h"

using namespace shard::ui::services;
using nlohmann::json;

namespace {

shard::contract::CoreState coreState()
{
  shard::contract::CoreState state;
  state.captureSubjectKind = "game";
  state.captureSubjectName = "Alpha";
  state.ringActive = true;
  state.ringSecondsBuffered = 20;
  state.ringMbUsed = 2;
  shard::contract::PerfSession session;
  session.capture.method = "game_capture";
  session.capture.name = "Alpha";
  session.capture.hookSize = "2560x1440";
  session.video = shard::contract::PerfSessionVideo{"1920x1080", "1280x720", 60, true, "", ""};
  state.perfSession = session;
  shard::contract::GameSessionInfo game;
  game.gameId = "steam:1";
  game.name = "Alpha";
  game.exe = "alpha.exe";
  game.primary = true;
  state.sessions = {game};
  return state;
}

json sample(double t, double lagged, const char* cause = "ok", double lostPct = 0)
{
  shard::contract::PerfSample out;
  out.t = t;
  out.active = true;
  out.fps = 58;
  out.lagged = lagged;
  out.lostPct = lostPct;
  out.cause = cause;
  return toJson(out);
}

void testSubject()
{
  CaptureModel model;
  auto settings = shard::contract::makeDefaultSettings();
  settings.replay.maxSeconds = 600;
  settings.video.fps = 60;
  model.configure(settings);
  CHECK(!model.status().available && model.status().maxSeconds == 600);
  model.connected(coreState(), 100000);
  const auto& status = model.status();
  CHECK(status.available && status.replayActive && status.bufferedBytes == 2 * 1024 * 1024);
  CHECK(status.subject.kind == "game" && status.subject.gameId == "steam:1" && status.subject.exe == "alpha.exe");
  CHECK(status.subject.width == 2560 && status.subject.height == 1440 && status.subject.fps == 60);
  CHECK_EQ(captureMethodLabel(status.subject.method), std::string("Game capture"));
  CHECK(model.icon("steam:1", "a.png") && !model.icon("steam:1", "a.png") && !model.icon("other", "b.png"));

  CHECK(model.apply("capture.subject", {{"kind", "monitor"}, {"name", "Desktop"}}, 101000));
  CHECK(status.subject.title == "Desktop" && status.subject.icon.empty() && status.subject.gameId.empty());
  CHECK(!model.apply("capture.subject", {{"kind", "monitor"}, {"name", "Desktop"}}, 101000));
  CHECK(model.apply("capture.method", {{"method", "wgc_monitor"}, {"reason", "desktop_subject"}}, 101000));
  CHECK_EQ(status.subject.method, std::string("wgc_monitor"));

  CHECK(model.disconnected() && !model.disconnected());
  CHECK(status.subject.kind == "none" && status.maxSeconds == 600 && !status.replayActive);
}

void testRecordingAndSaves()
{
  CaptureModel model;
  model.connected(coreState(), 1000);
  const auto& status = model.status();
  model.apply("recording.state", {{"active", true}, {"path", "a.mp4"}}, 5000);
  model.apply("recording.state", {{"active", true}, {"path", "a.mp4"}}, 6000); // repeated: same start
  CHECK(status.recording && status.recordingStartedAt == 5000 && status.recordingPath == "a.mp4");
  model.apply("error", {{"code", "STORAGE_SLOW"}, {"message", "slow"}}, 7000);
  CHECK(status.notices.size() == 1 && status.notices[0].id == "slow-drive");
  model.apply("recording.state", {{"active", false}, {"path", "a.mp4"}}, 8000);
  CHECK(!status.recording && status.recordingStartedAt == 0 && status.notices.empty());

  CHECK(model.saveRequested(9000) && status.saving && status.pendingSaves == 0);
  model.saveAnswered({{"request", 4}}, 9001);
  CHECK(status.saving && status.pendingSaves == 1);
  model.apply("clip.queued", {{"request", 5}}, 9100); // a hotkey
  CHECK_EQ(status.pendingSaves, 2);
  model.apply("clip.saved", {{"request", 4}}, 9200);
  model.apply("error", {{"code", "ENCODER_FAIL"}, {"request", 5}, {"message", "x"}}, 9300);
  CHECK(!status.saving);
  model.saveRequested(9400);
  CHECK(model.saveAnswered(nullptr, 9500) && !status.saving); // refused
  model.apply("clip.queued", {{"request", 6}}, 10000);
  CHECK(!model.tick(10000 + CaptureModel::kSaveStallMs) && status.saving);
  CHECK(model.tick(10001 + CaptureModel::kSaveStallMs) && !status.saving);
}

void testLosses()
{
  CaptureModel model;
  model.connected(coreState(), 100000); // 20 seconds: 80000..100000
  const auto& status = model.status();
  model.apply("perf.stats", sample(81000, 5, "gpu_starved"), 100000);
  model.apply("perf.stats", sample(82010, 7, "gpu_starved"), 100000); // a little late: same span
  model.apply("perf.stats", sample(83010, 0), 100000);
  model.apply("perf.stats", sample(90000, 1), 100000);
  CHECK_EQ(status.losses.size(), size_t{2});
  auto spans = bufferLoss(status);
  CHECK(spans.size() == 2 && spans[0].start == 0 && std::abs(spans[0].end - 2.01) < 1e-9 && spans[0].frames == 12);
  CHECK(spans.size() == 2 && spans[1].start == 9 && spans[1].end == 10);
  // They slide left with the buffer and fall out of it.
  model.apply("ring.stats", {{"secondsBuffered", 20}, {"mbUsed", 1}}, 109500);
  spans = bufferLoss(status);
  CHECK(spans.size() == 1 && spans[0].start == 0 && spans[0].end == 0.5);

  model.apply("perf.stats", sample(109000, 9, "encoder_overloaded", 12.345), 109500);
  CHECK(status.notices.size() == 1 && status.notices[0].text == "Dropping frames (12%)");
  model.apply("perf.stats", sample(110000, 0), 110500);
  CHECK(status.notices.empty() && status.subject.fps == 58);
}

void testNotices()
{
  CaptureModel model;
  auto state = coreState();
  state.sessions[0].elevated = true;
  model.connected(state, 0);
  CHECK(model.status().notices.empty()); // not Windows
  model.setElevationMatters(true);
  CHECK(model.sessions(state.sessions));
  CHECK(model.status().notices.size() == 1 && model.status().notices[0].text.rfind("Alpha runs as administrator", 0) == 0);
  CHECK(model.hotkeysReachElevated(true) && model.status().notices.empty());
  model.apply("capture.method", {{"method", "pipewire_desktop_window"}, {"reason", "vkcapture_not_enabled"}}, 1);
  CHECK(model.status().notices.size() == 1 && model.status().notices[0].id == "screen-capture");
  model.apply("capture.method", {{"method", "pipewire_desktop_window"}, {"reason", "vkcapture_socket_busy"}}, 1);
  CHECK(model.status().notices.size() == 1 && model.status().notices[0].detail.rfind("Another program", 0) == 0);
  model.apply("capture.method", {{"method", "pipewire_desktop"}, {"reason", "vkcapture_not_enabled"}}, 1);
  CHECK(model.status().notices.size() == 1 && model.status().notices[0].text.rfind("This desktop doesn't tell", 0) == 0);
  model.apply("capture.method", {{"method", "pipewire_desktop"}, {"reason", "game_minimized_no_frames"}}, 1);
  CHECK(model.status().notices.empty());
  model.apply("capture.method", {{"method", "none"}, {"reason", "portal_waiting"}}, 1);
  CHECK(model.status().notices.size() == 1 && model.status().notices[0].id == "no-picture" &&
        !model.status().notices[0].warning);
  model.apply("capture.method", {{"method", "pipewire_desktop"}, {"reason", "portal_denied"}}, 1);
  CHECK(model.status().notices.size() == 1 && model.status().notices[0].warning);
  model.apply("capture.method", {{"method", "none"}, {"reason", "waiting_for_first_frame"}}, 1);
  CHECK(model.status().notices.empty());
}

void testErrors()
{
  for (const char* code : {"STORAGE_SLOW", "STORAGE_FAILED", "STORAGE_FULL", "STORAGE_DENIED"}) {
    const auto text = describeCoreError(code, "reason");
    CHECK(text.storage && text.detail == "reason" && text.text != "reason");
  }
  CHECK_EQ(describeCoreError("NEW_CODE", "Words").text, std::string("Words"));
  CHECK(!describeCoreError("NEW_CODE", "").text.empty());
  CHECK(!describeCoreError("ENCODER_FAIL", "").text.empty());
}

} // namespace

void servicestest::runCaptureTests()
{
  testSubject();
  testRecordingAndSaves();
  testLosses();
  testNotices();
  testErrors();
}
