#include "perf_monitor.h"

#include "capture/sources.h"
#include "log.h"
#include "system_info.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>

namespace shard {

namespace {

using namespace std::chrono;

constexpr auto kSliceInterval = milliseconds(250);
constexpr int kSlicesPerSecond = 4;
// Classification window: long enough to ignore one late frame, short enough
// that the hint follows the game's load.
constexpr size_t kWindowSlices = 5 * kSlicesPerSecond;
// Two hours of 250 ms slices covers the longest replay buffer and typical
// recordings; older history is dropped.
constexpr size_t kMaxSlices = 2 * 3600 * kSlicesPerSecond;
constexpr uint64_t kHeartbeatUs = 30ull * 1000 * 1000;
// One classification window: start-up losses must roll out before a cause
// is reported.
constexpr uint64_t kOutputWarmupUs = kWindowSlices * 250000ull;

int64_t unixMs()
{
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

double rounded(double value, double scale = 10.0)
{
  return std::round(value * scale) / scale;
}

const char* gpuPriorityName(gpu::PriorityResult result)
{
  switch (result) {
    case gpu::PriorityResult::Success: return "set";
    case gpu::PriorityResult::Failed: return "failed";
    default: return "unknown";
  }
}

nlohmann::json pathJson(const EncoderPath& path)
{
  return {{"encoder", path.encoderId},
          {"zeroCopy", path.zeroCopy},
          {"textureCapable", path.hardware},
          {"nv12Texture", path.zeroCopy},
          {"gpuScaling", path.scaled},
          {"fellBack", path.fellBack},
          {"reason", path.reason},
          {"settings", path.settings}};
}

WindowTotals totalsOf(const std::deque<FrameSlice>& slices, size_t count)
{
  WindowTotals totals;
  const size_t first = slices.size() > count ? slices.size() - count : 0;
  for (size_t i = first; i < slices.size(); ++i)
    addSlice(totals, slices[i]);
  return totals;
}

double percentOf(uint32_t part, uint32_t whole)
{
  return whole ? rounded(100.0 * part / whole, 100.0) : 0.0;
}

} // namespace

PerfMonitor::PerfMonitor(App& app, Config& config, Events& events, SourceManager& sources, EncodeHub& hub)
    : app_(app), config_(config), events_(events), sources_(sources), hub_(hub), elevated_(processElevated()),
      hags_(hagsEnabled(app.graphicsAdapter().luid))
{
  hub_.setSessionListener([this](const EncoderPath& path) { sessionStarted(path); });
}

PerfMonitor::~PerfMonitor()
{
  hub_.setSessionListener(nullptr);
  stop();
}

uint64_t PerfMonitor::nowUs()
{
  return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

void PerfMonitor::start()
{
  std::lock_guard<std::mutex> lock(wakeMutex_);
  if (running_)
    return;
  // Open synchronously so the first session log already knows whether GPU
  // engine counters are available.
  if (!gpu_.isOpen()) {
    const uint64_t openedAt = nowUs();
    const bool ok = gpu_.open();
    {
      std::lock_guard<std::mutex> state(mutex_);
      gpuCountersAvailable_ = ok;
      gpuCountersError_ = gpu_.lastError();
    }
    if (ok)
      logFormat("[perf][info] gpu_engine_counters=available source=\"\\GPU Engine(*)\\Utilization Percentage\" open_ms=%llu",
                static_cast<unsigned long long>((nowUs() - openedAt) / 1000));
    else
      logFormat("[perf][warn] gpu_engine_counters=unavailable error=\"%s\"", gpu_.lastError().c_str());
  }
  running_ = true;
  thread_ = std::thread([this] { run(); });
}

void PerfMonitor::stop()
{
  {
    std::lock_guard<std::mutex> lock(wakeMutex_);
    if (!running_)
      return;
    running_ = false;
  }
  wake_.notify_all();
  if (thread_.joinable())
    thread_.join();
}

void PerfMonitor::setLaunchMode(std::string mode)
{
  std::lock_guard<std::mutex> lock(mutex_);
  launchMode_ = std::move(mode);
}

void PerfMonitor::setOutputs(std::function<bool()> replayActive, std::function<bool()> recordingActive)
{
  replayActive_ = std::move(replayActive);
  recordingActive_ = std::move(recordingActive);
}

void PerfMonitor::sessionStarted(const EncoderPath& path)
{
  std::ostringstream line;
  line << "[encoder][" << (path.zeroCopy ? "info" : "warn") << "] encoder=" << path.encoderId
       << " zero_copy=" << (path.zeroCopy ? "true" : "false") << " hardware=" << (path.hardware ? "true" : "false")
       << " scaled=" << (path.scaled ? "true" : "false") << " fallback=" << (path.fellBack ? "true" : "false");
  if (!path.reason.empty())
    line << " reason=" << path.reason;
  line << " settings=" << path.settings.dump();
  logLine(line.str());

  std::lock_guard<std::mutex> lock(mutex_);
  path_ = path;
  texturePath_.store(path.zeroCopy);
  logSessionLocked("session_started");
  // Opening an encoder can cost a few render deadlines. They are recorded on
  // clips, but not reported as a cause.
  warmupUntilUs_ = nowUs() + kOutputWarmupUs;
}

std::vector<uint32_t> PerfMonitor::targetPids() const
{
  const auto subject = sources_.subject();
  if (subject.kind == SourceManager::Subject::Kind::Window && subject.pid)
    return {subject.pid};
  return {};
}

FrameCounters PerfMonitor::readCounters() const
{
  const auto counters = app_.pipeline().counters();
  return {counters.ticks, counters.lagged, counters.gpuBlocked, counters.stalled, counters.composed};
}

nlohmann::json PerfMonitor::sessionJsonLocked() const
{
  const auto adapter = app_.graphicsAdapter();
  const auto& hags = hags_;
  const auto capture = sources_.captureStatus();
  nlohmann::json video = nullptr;
  if (app_.pipeline().running()) {
    const auto format = app_.pipeline().format();
    const auto text = [](CaptureSize size) { return std::to_string(size.width) + "x" + std::to_string(size.height); };
    video = {{"base", text(format.canvas)},
             {"output", text(format.output)},
             {"fps", format.fps},
             {"rescaled", format.canvas != format.output},
             {"scale", "bilinear"},
             {"format", "NV12"}};
  }
  // Both outputs share one session; show it for the ones using it.
  const auto encoder = [&](const std::function<bool()>& active) {
    return path_ && active && active() ? pathJson(*path_) : nlohmann::json(nullptr);
  };
  return {
      {"elevated", elevated_},
      {"launch", launchMode_},
      {"gpuPriority", gpuPriorityName(app_.gpuPriority())},
      {"processPriority", processPriorityClassName()},
      {"hags", hags ? nlohmann::json(*hags) : nlohmann::json(nullptr)},
      {"adapter",
       {{"name", adapter.name},
        {"vendor", gpuVendorName(adapter.vendorId)},
        {"driver", formatDriverVersion(adapter.driverVersion, adapter.vendorId)}}},
      {"capture",
       {{"subject", capture.subject},
        {"name", capture.name},
        {"pid", capture.pid},
        {"method", capture.method},
        {"reason", capture.reason},
        {"hookApi", capture.hookApi.empty() ? nlohmann::json(nullptr) : nlohmann::json(capture.hookApi)},
        {"hookMode", capture.hookMode.empty() ? nlohmann::json(nullptr) : nlohmann::json(capture.hookMode)},
        {"hookSize", std::to_string(capture.hookWidth) + "x" + std::to_string(capture.hookHeight)}}},
      {"video", video},
      {"encoders", {{"replay", encoder(replayActive_)}, {"recording", encoder(recordingActive_)}}},
      {"gpuCounters", {{"available", gpuCountersAvailable_}, {"error", gpuCountersError_}}},
  };
}

void PerfMonitor::logSessionLocked(const char* reason)
{
  const nlohmann::json session = sessionJsonLocked();
  const auto& capture = session["capture"];
  const auto& video = session["video"];
  std::ostringstream line;
  const auto text = [](const nlohmann::json& value) {
    return value.is_null() ? std::string("unknown") : value.is_string() ? value.get<std::string>() : value.dump();
  };
  line << "[perf-session][info] reason=" << reason << " elevated=" << text(session["elevated"])
       << " launch=" << text(session["launch"]) << " gpu_priority=" << text(session["gpuPriority"])
       << " cpu_priority_class=" << text(session["processPriority"])
       << " hags=" << (session["hags"].is_null() ? "unknown" : session["hags"].get<bool>() ? "on" : "off")
       << " gpu=\"" << text(session["adapter"]["name"]) << "\" vendor=" << text(session["adapter"]["vendor"])
       << " driver=\"" << text(session["adapter"]["driver"]) << "\""
       << " capture_method=" << text(capture["method"]) << " capture_reason=" << text(capture["reason"])
       << " subject=" << text(capture["subject"]) << " subject_name=\"" << text(capture["name"]) << "\""
       << " pid=" << text(capture["pid"]) << " hook_api=" << text(capture["hookApi"])
       << " hook_mode=" << text(capture["hookMode"]) << " hook_size=" << text(capture["hookSize"]);
  if (!video.is_null())
    line << " base=" << text(video["base"]) << " output=" << text(video["output"]) << " fps=" << text(video["fps"])
         << " rescaled=" << text(video["rescaled"]) << " scale=" << text(video["scale"])
         << " format=" << text(video["format"]);
  if (path_)
    line << " encoder=" << path_->encoderId << " zero_copy=" << (path_->zeroCopy ? "true" : "false");
  line << " gpu_engine_counters=" << (gpuCountersAvailable_ ? "available" : "unavailable");
  logLine(line.str());
}

nlohmann::json PerfMonitor::lagJson(int64_t start, int64_t end) const
{
  const auto startUs = static_cast<uint64_t>(std::max<int64_t>(0, start)), endUs = static_cast<uint64_t>(std::max<int64_t>(0, end));
  std::lock_guard<std::mutex> lock(mutex_);
  if (slices_.empty() || endUs <= startUs || slices_.front().startUs > startUs + 1000000)
    return nullptr;
  const ClipLag lag = clipLagFromSlices(slices_, startUs, endUs);
  nlohmann::json segments = nlohmann::json::array();
  for (const auto& segment : lag.segments)
    segments.push_back({{"start", rounded(segment.start, 100.0)},
                        {"end", rounded(segment.end, 100.0)},
                        {"lagged", segment.lagged},
                        {"skipped", segment.stalled},
                        {"cause", perfCauseName(segment.cause)}});
  // "skipped": frames the encoder had no room for, at the time they were lost.
  return {{"frames", lag.frames},
          {"lagged", lag.lagged},
          {"skipped", lag.stalled},
          {"cause", perfCauseName(lag.cause)},
          {"segments", segments}};
}

nlohmann::json PerfMonitor::stateJson() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return {{"session", sessionJsonLocked()}, {"latest", latest_}};
}

void PerfMonitor::run()
{
  const bool gpuOk = gpu_.isOpen();
  bool sampleTimed = false;

  FrameCounters previous = readCounters();
  uint64_t previousUs = nowUs();
  uint64_t lastHeartbeatUs = nowUs();
  int tick = 0;

  for (;;) {
    {
      std::unique_lock<std::mutex> lock(wakeMutex_);
      wake_.wait_for(lock, kSliceInterval, [this] { return !running_; });
      if (!running_)
        break;
    }
    const uint64_t now = nowUs();
    const FrameCounters current = readCounters();
    {
      const FrameSlice slice = frameSlice(previous, current, texturePath_.load(), previousUs, now);
      std::lock_guard<std::mutex> lock(mutex_);
      slices_.push_back(slice);
      while (slices_.size() > kMaxSlices)
        slices_.pop_front();
    }
    previous = current;
    previousUs = now;
    if (++tick % kSlicesPerSecond != 0)
      continue;

    const std::vector<uint32_t> pids = targetPids();
    const uint64_t sampleStartUs = nowUs();
    const GpuEngineSample gpuSample = gpuOk ? gpu_.sample(app_.graphicsAdapter().luid, pids) : GpuEngineSample{};
    if (gpuOk && !sampleTimed) {
      // PDH expands one instance per process and engine; record its cost once.
      logFormat("[perf][info] gpu_engine_counters first_sample_ms=%.1f",
                (nowUs() - sampleStartUs) / 1000.0);
      sampleTimed = true;
    }
    const bool outputsActive = hub_.running();
    const bool priorityActive = app_.gpuPriority() == gpu::PriorityResult::Success;
    const double frameTimeMs = app_.pipeline().counters().frameTimeMs;
    const bool gameTarget = !pids.empty();

    std::lock_guard<std::mutex> lock(mutex_);
    // PDH utilization covers exactly the last second: attribute it to that
    // second's slices so losses are judged by the load when they happened.
    for (size_t i = slices_.size() > kSlicesPerSecond ? slices_.size() - kSlicesPerSecond : 0; i < slices_.size(); ++i) {
      slices_[i].engine3d = gpuSample.available ? gpuSample.engine3d : -1;
      slices_[i].videoEncode = gpuSample.available ? gpuSample.videoEncode : -1;
    }
    const WindowTotals second = totalsOf(slices_, kSlicesPerSecond);
    const WindowTotals window = totalsOf(slices_, kWindowSlices);
    // Frames that actually reached the encoder in the last second.
    const double fps = second.encodedPerSecond();
    const PerfCause cause = outputsActive && now >= warmupUntilUs_ ? classifyFrameLoss(window) : PerfCause::Ok;
    const std::string hint = perfCauseHint(cause, priorityActive);
    nlohmann::json gpuJson = {{"available", gpuSample.available}};
    if (gpuSample.available) {
      gpuJson["engine3d"] = rounded(gpuSample.engine3d);
      gpuJson["videoEncode"] = rounded(gpuSample.videoEncode);
      gpuJson["copy"] = rounded(gpuSample.copy);
      gpuJson["game3d"] = gameTarget ? nlohmann::json(rounded(gpuSample.target3d)) : nlohmann::json(nullptr);
      gpuJson["shard3d"] = rounded(gpuSample.self3d);
      gpuJson["shardEncode"] = rounded(gpuSample.selfEncode);
      gpuJson["top3dPid"] = gpuSample.top3dPid;
      gpuJson["top3d"] = rounded(gpuSample.top3d);
    }
    latest_ = {{"t", unixMs()},
               {"active", outputsActive},
               {"fps", rounded(fps, 100.0)},
               {"frameTimeMs", rounded(frameTimeMs, 100.0)},
               {"rendered", second.rendered},
               {"lagged", second.lagged},
               {"encoded", second.encoded},
               {"skipped", 0},
               {"stalled", second.stalled},
               {"backlogMs", 0},
               {"renderLagPct", percentOf(window.lagged, window.rendered)},
               {"lostPct", percentOf(window.lagged + window.stalled, window.rendered)},
               {"encoderSkipPct", 0},
               {"gpu", gpuJson},
               {"cause", perfCauseName(cause)},
               {"hint", hint.empty() ? nlohmann::json(nullptr) : nlohmann::json(hint)}};
    events_.emit("perf.stats", latest_);

    const auto gpuText = [&] {
      std::ostringstream text;
      if (!gpuSample.available)
        return std::string(" gpu_engines=unavailable");
      text << " gpu_3d=" << rounded(gpuSample.engine3d) << " gpu_encode=" << rounded(gpuSample.videoEncode)
           << " game_3d=" << (gameTarget ? std::to_string(int(gpuSample.target3d + 0.5)) : std::string("n/a"))
           << " shard_3d=" << rounded(gpuSample.self3d) << " top_3d_pid=" << gpuSample.top3dPid
           << " top_3d=" << rounded(gpuSample.top3d);
      return text.str();
    };
    if (cause != cause_) {
      std::ostringstream line;
      if (cause == PerfCause::Ok) {
        line << "[perf][info] cause=ok previous=" << perfCauseName(cause_)
             << " duration_ms=" << (now - causeSinceUs_) / 1000;
      } else {
        line << "[perf][warn] cause=" << perfCauseName(cause) << " previous=" << perfCauseName(cause_);
      }
      line << " render_lag_pct=" << percentOf(window.lagged, window.rendered)
           << " lost_pct=" << percentOf(window.lagged + window.stalled, window.rendered)
           << " fps=" << rounded(fps, 100.0) << " frame_time_ms=" << rounded(frameTimeMs, 100.0) << gpuText();
      if (!hint.empty())
        line << " hint=\"" << hint << "\"";
      logLine(line.str());
      cause_ = cause;
      causeSinceUs_ = now;
    }
    if (outputsActive && now - lastHeartbeatUs >= kHeartbeatUs) {
      const WindowTotals heartbeat = totalsOf(slices_, kHeartbeatUs / 250000);
      std::ostringstream line;
      line << "[perf][info] heartbeat window_s=30 rendered=" << heartbeat.rendered
           << " lagged=" << heartbeat.lagged << " stalled=" << heartbeat.stalled << " encoded=" << heartbeat.encoded
           << " cause=" << perfCauseName(cause)
           << " fps=" << rounded(fps, 100.0) << " frame_time_ms=" << rounded(frameTimeMs, 100.0) << gpuText();
      logLine(line.str());
      lastHeartbeatUs = now;
    }
  }
}

} // namespace shard
