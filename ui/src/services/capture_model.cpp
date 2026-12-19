#include "services/capture_model.h"

#include "services/core_messages.h"
#include "services/text.h"
#include "services/wire_format.h"

#include "shard/util/json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <tuple>

namespace shard::ui::services {

std::vector<ProcessInfo> distinctPrograms(std::vector<ProcessInfo> processes)
{
  std::stable_sort(processes.begin(), processes.end(), [](const auto& a, const auto& b) {
    return a.exe != b.exe ? a.exe < b.exe : !a.title.empty() && b.title.empty();
  });
  processes.erase(std::unique(processes.begin(), processes.end(), [](const auto& a, const auto& b) { return a.exe == b.exe; }), processes.end());
  std::stable_partition(processes.begin(), processes.end(), [](const auto& process) { return !process.title.empty(); });
  return processes;
}

using nlohmann::json;
using util::jsonBoolOr;
using util::jsonNumberOr;
using util::jsonStringOr;

namespace {

constexpr double kBytesPerMb = 1024.0 * 1024.0;
// Samples arrive once per second; a little late still continues a span.
constexpr double kSpanGapMs = 1500;
constexpr size_t kMaxSpans = 512;

// "2560x1440", "0x0" when unknown.
std::pair<int, int> sizeFromText(const std::string& text)
{
  int width = 0, height = 0;
  if (std::sscanf(text.c_str(), "%dx%d", &width, &height) != 2 || width <= 0 || height <= 0)
    return {0, 0};
  return {width, height};
}

std::string percent(double value)
{
  char text[32];
  std::snprintf(text, sizeof(text), value < 10 && value != std::floor(value) ? "%.1f%%" : "%.0f%%", value);
  return text;
}

} // namespace

bool CaptureModel::configure(const contract::Settings& settings)
{
  configuredFps_ = settings.video.fps;
  const double before = status_.maxSeconds;
  status_.maxSeconds = settings.replay.maxSeconds;
  return update() || before != status_.maxSeconds;
}

bool CaptureModel::connected(const contract::CoreState& state, double now)
{
  saves_.clear();
  requesting_ = 0;
  losses_.clear();
  slowDrive_ = false;
  status_.available = true;
  status_.subject = {};
  status_.subject.kind = state.captureSubjectKind;
  status_.subject.title = state.captureSubjectName.value_or("");
  status_.replayActive = state.ringActive;
  status_.bufferedSeconds = state.ringSecondsBuffered;
  status_.bufferedBytes = state.ringMbUsed * kBytesPerMb;
  status_.bufferedAt = now;
  status_.recordingStartedAt = state.recordingActive ? now : 0;
  status_.recording = state.recordingActive;
  status_.recordingPath = state.recordingPath;
  status_.session = state.perfSession;
  status_.latest = state.perfLatest;
  sessions_ = state.sessions;
  noteSession();
  update();
  return true;
}

bool CaptureModel::disconnected()
{
  if (!status_.available)
    return false;
  const double maxSeconds = status_.maxSeconds;
  status_ = {};
  status_.maxSeconds = maxSeconds;
  sessions_.clear();
  losses_.clear();
  saves_.clear();
  requesting_ = 0;
  slowDrive_ = false;
  update();
  return true;
}

bool CaptureModel::apply(const std::string& event, const json& params, double now)
{
  bool changed = false;
  if (saves_.apply(event, params)) {
    savesChangedAt_ = now;
    changed = true;
  }
  if (event == "ring.stats") {
    status_.bufferedSeconds = jsonNumberOr(params, "secondsBuffered", 0);
    status_.bufferedBytes = jsonNumberOr(params, "mbUsed", 0) * kBytesPerMb;
    status_.bufferedAt = now;
    status_.replayActive = status_.replayActive || status_.bufferedSeconds > 0;
    changed = true;
  } else if (event == "capture.subject") {
    const std::string kind = jsonStringOr(params, "kind", "none");
    const std::string title = jsonStringOr(params, "name", "");
    if (kind != status_.subject.kind || title != status_.subject.title) {
      status_.subject.kind = kind;
      status_.subject.title = title;
      status_.subject.icon.clear();
      status_.session.reset(); // it described the previous subject
      changed = true;
    }
  } else if (event == "capture.method") {
    status_.subject.method = jsonStringOr(params, "method", "none");
    status_.subject.methodReason = jsonStringOr(params, "reason", "");
    changed = true;
  } else if (event == "recording.state") {
    const bool active = jsonBoolOr(params, "active", false);
    if (active != status_.recording)
      status_.recordingStartedAt = active ? now : 0;
    status_.recording = active;
    status_.recordingPath = active ? jsonStringOr(params, "path", "") : "";
    slowDrive_ = false;
    changed = true;
  } else if (event == "error") {
    if (jsonStringOr(params, "code", "") == "STORAGE_SLOW" && status_.recording) {
      slowDrive_ = true;
      slowDriveDetail_ = jsonStringOr(params, "message", "");
      changed = true;
    }
  } else if (event == "perf.stats") {
    const auto sample = contract::perfSampleFromJson(params);
    noteSample(sample);
    status_.latest = sample;
    // Nothing is being written: the buffer is off, whatever it held.
    if (!sample.active)
      status_.replayActive = false;
    else if (!status_.recording)
      status_.replayActive = true;
    changed = true;
  }
  return update() || changed;
}

bool CaptureModel::sessions(const std::vector<contract::GameSessionInfo>& sessions)
{
  sessions_ = sessions;
  return update();
}

bool CaptureModel::session(const contract::PerfSession& session)
{
  status_.session = session;
  noteSession();
  update();
  return true;
}

bool CaptureModel::icon(const std::string& gameId, const std::string& path)
{
  if (gameId.empty() || status_.subject.gameId != gameId || status_.subject.icon == path)
    return false;
  status_.subject.icon = path;
  return true;
}

bool CaptureModel::hotkeysReachElevated(bool covered)
{
  covered_ = covered;
  return update();
}

bool CaptureModel::saveRequested(double now)
{
  ++requesting_;
  savesChangedAt_ = now;
  return update();
}

bool CaptureModel::saveAnswered(const json& reply, double now)
{
  requesting_ = std::max(0, requesting_ - 1);
  if (reply.is_object() && reply.contains("request"))
    saves_.queued(reply["request"]);
  savesChangedAt_ = now;
  return update();
}

bool CaptureModel::tick(double now)
{
  if (saves_.size() && now - savesChangedAt_ > kSaveStallMs)
    saves_.clear();
  return update();
}

void CaptureModel::noteSample(const contract::PerfSample& sample)
{
  const double lost = sample.lagged + sample.stalled + sample.skipped;
  if (!sample.active || lost <= 0)
    return;
  const double start = sample.t - 1000;
  if (!losses_.empty() && start - losses_.back().end <= kSpanGapMs - 1000 && losses_.back().cause == sample.cause) {
    losses_.back().end = sample.t;
    losses_.back().frames += lost;
    return;
  }
  losses_.push_back({start, sample.t, lost, sample.cause});
  if (losses_.size() > kMaxSpans)
    losses_.erase(losses_.begin());
}

void CaptureModel::noteSession()
{
  if (!status_.session)
    return;
  const auto& capture = status_.session->capture;
  status_.subject.method = capture.method;
  status_.subject.methodReason = capture.reason;
}

bool CaptureModel::update()
{
  const CaptureSubject subjectBefore = status_.subject;
  const auto noticesBefore = status_.notices;
  const auto lossesBefore = status_.losses;
  const bool savingBefore = status_.saving;
  const int pendingBefore = status_.pendingSaves;

  auto& subject = status_.subject;
  const contract::GameSessionInfo* session = nullptr;
  for (const auto& entry : sessions_)
    if (subject.kind == "game" && entry.name == subject.title)
      session = &entry;
  for (const auto& entry : sessions_)
    if (subject.kind == "game" && !session && entry.primary)
      session = &entry;
  const std::string gameBefore = subject.gameId;
  subject.gameId = session ? session->gameId : "";
  subject.exe = session ? session->exe : "";
  subject.elevated = session && session->elevated.value_or(false);
  if (subject.gameId != gameBefore)
    subject.icon.clear();
  subject.width = subject.height = 0;
  subject.fps = 0;
  if (subject.kind != "none") {
    if (status_.session) {
      // The hook reports the game's own size; everything else is captured at
      // the size of the canvas.
      std::tie(subject.width, subject.height) = sizeFromText(status_.session->capture.hookSize);
      if (!subject.width && status_.session->video)
        std::tie(subject.width, subject.height) = sizeFromText(status_.session->video->base);
    }
    subject.fps = status_.latest && status_.latest->active ? status_.latest->fps : configuredFps_;
  }

  const double oldest = status_.bufferedAt - status_.bufferedSeconds * 1000;
  std::erase_if(losses_, [&](const LossSpan& span) { return span.end <= oldest; });
  status_.losses = losses_;

  status_.pendingSaves = static_cast<int>(saves_.size());
  status_.saving = requesting_ > 0 || status_.pendingSaves > 0;

  status_.notices.clear();
  if (const auto& latest = status_.latest; latest && latest->active && latest->cause != "ok") {
    std::string detail = percent(latest->lostPct) + " of frames lost in the last 5 s.";
    if (latest->hint && !latest->hint->empty())
      detail += " " + *latest->hint;
    if (latest->gpu.available)
      detail += " GPU 3D " + percent(std::round(latest->gpu.engine3d.value_or(0))) + " \xc2\xb7 Video encoder " +
                percent(std::round(latest->gpu.videoEncode.value_or(0))) + ".";
    status_.notices.push_back(
        {"dropping-frames", true, "Dropping frames (" + percent(latest->lostPct) + ")", std::move(detail)});
  }
  if (slowDrive_)
    status_.notices.push_back({"slow-drive", true, describeCoreError("STORAGE_SLOW", "").text, slowDriveDetail_});
  auto missing = describeMissingPicture(subject.methodReason);
  const bool noPicture = !missing.text.empty();
  if (noPicture)
    status_.notices.push_back({"no-picture", subject.methodReason != "portal_waiting", std::move(missing.text),
                               std::move(missing.detail)});
  // Without window information (GNOME, for example) a game is recorded as the
  // whole desktop.
  const bool wholeDesktop = subject.kind == "game" && subject.method == "pipewire_desktop" &&
                            !subject.methodReason.starts_with("game_minimized");
  if (!noPicture && (subject.method == "pipewire_desktop_window" || wholeDesktop)) {
    std::string advice = "For game capture, turn on \"Game capture for all Vulkan/Proton games\" in Settings "
                         "\xe2\x80\xba Capture, or add OBS_VKCAPTURE=1 %command% to the game's Steam launch options, "
                         "then restart the game.";
    if (subject.methodReason == "vkcapture_socket_busy")
      advice = "Another program, for example OBS, already receives the pictures of games. Close it, then restart the game.";
    else if (subject.methodReason == "vkcapture_picture_unusable")
      advice = "The picture this game offers for game capture can't be read on this graphics card.";
    status_.notices.push_back(
        {"screen-capture", false,
         wholeDesktop ? "This desktop doesn't tell Shard where the game's window is, so the whole screen is recorded."
                      : "This game is recorded through screen capture, so windows and panels on top of it are recorded too.",
         std::move(advice)});
  }
  if (elevationMatters_ && !covered_)
    for (const auto& entry : sessions_)
      if (entry.primary && entry.elevated.value_or(false)) {
        status_.notices.push_back(
            {"elevated-game", true,
             (entry.name.empty() ? entry.exe : entry.name) +
                 " runs as administrator, so your shortcuts can't reach it while it has focus.",
             "Turn on Recording priority in Settings \xe2\x80\xba App to fix this."});
        break;
      }

  return !(subject == subjectBefore) || status_.notices != noticesBefore || status_.losses != lossesBefore ||
         status_.saving != savingBefore || status_.pendingSaves != pendingBefore;
}

std::vector<BufferLoss> bufferLoss(const CaptureStatus& status)
{
  std::vector<BufferLoss> out;
  const double origin = status.bufferedAt - status.bufferedSeconds * 1000;
  for (const auto& span : status.losses) {
    const double start = std::clamp((span.start - origin) / 1000, 0.0, status.bufferedSeconds);
    const double end = std::clamp((span.end - origin) / 1000, 0.0, status.bufferedSeconds);
    if (end > start)
      out.push_back({start, end, span.frames, span.cause});
  }
  return out;
}

} // namespace shard::ui::services
