#include "services/diagnostics_bundle.h"

#include "services/library_query.h"
#include "services/text.h"

#include "shard/policy/recording_priority.h"
#include "shard/util/json.h"

#include <algorithm>
#include <cmath>
#include <fstream>

namespace shard::ui::services {

using nlohmann::json;

namespace {

// Bounds a single member; session logs are pruned well below this.
constexpr uintmax_t kMaxMemberBytes = 256ull << 20;
constexpr size_t kPriorSessions = 2;
constexpr size_t kRecentClips = 50;

constexpr const char* kReadme = R"(Shard diagnostics bundle

system-info.json            App, OS, CPU, GPU, displays, capture/video settings,
                            Recording priority state and the core's session
                            diagnostics (elevation, GPU priority, HAGS, driver,
                            capture method, hook status, encoder and settings,
                            base/output resolution, FPS).
logs/core-current.log       Readable log of this app session, including every
                            core line ([perf], [perf-session], [capture-method],
                            [capture-health], [encoder]).
logs/*.jsonl                The same logs as recorded (current and previous sessions).
perf/*.jsonl                perf.stats samples, one per second: rendered/lagged
                            frames (render lag), encoder-skipped frames, frame
                            time, GPU 3D/VideoEncode utilization and the cause.
clips/recent-clips.json     Recent clips and recordings with their lag markers.

Nothing in this bundle is uploaded automatically.
)";

std::optional<std::string> readNewest(const std::string& path, std::optional<uintmax_t> bytes = std::nullopt)
{
  std::error_code ec;
  const uintmax_t size = bytes ? *bytes : std::filesystem::file_size(toPath(path), ec);
  std::ifstream in(toPath(path), std::ios::binary);
  if (ec || !in)
    return std::nullopt;
  std::string data(static_cast<size_t>(std::min(size, kMaxMemberBytes)), '\0');
  in.seekg(static_cast<std::streamoff>(size - data.size()));
  in.read(data.data(), static_cast<std::streamsize>(data.size()));
  data.resize(static_cast<size_t>(std::max<std::streamsize>(0, in.gcount())));
  return data;
}

std::string readableLog(const std::string& jsonl)
{
  std::string out;
  for (size_t start = 0; start < jsonl.size();) {
    const size_t end = std::min(jsonl.find('\n', start), jsonl.size());
    const std::string raw = jsonl.substr(start, end - start);
    start = end + 1;
    if (trimText(raw).empty())
      continue;
    const json line = json::parse(raw, nullptr, false);
    if (!line.is_object()) {
      out += raw + "\n";
      continue;
    }
    const std::string severity = util::jsonStringOr(line, "severity", "");
    const double time = util::jsonNumberOr(line, "t", -1);
    out += (time >= 0 ? isoTimestamp(static_cast<int64_t>(time)) : "?") + " " + util::jsonStringOr(line, "level", "?") +
           (severity.empty() ? "" : "/" + severity) + " " + util::jsonStringOr(line, "text", "") + "\n";
  }
  return out;
}

json displayJson(const platform::DisplayInfo& display)
{
  return {{"id", display.id},
          {"label", display.name},
          {"size", {{"width", display.width}, {"height", display.height}}},
          {"scaleFactor", display.scale},
          {"refreshHz", display.refreshHz},
          {"primary", display.primary}};
}

json gpuJson(const platform::GpuInfo& gpu)
{
  return {{"name", gpu.name},
          {"vendorId", gpu.vendorId},
          {"deviceId", gpu.deviceId},
          {"driverVersion", gpu.driver},
          {"dedicatedMb", gpu.dedicatedMb}};
}

template <class T, class Write> json arrayOf(const std::vector<T>& items, Write write)
{
  json out = json::array();
  for (const auto& item : items)
    out.push_back(write(item));
  return out;
}

json orNull(const json& object, const char* key)
{
  return object.is_object() && object.contains(key) ? object[key] : json();
}

} // namespace

json diagnosticsSystemInfo(const DiagnosticsFacts& facts)
{
  const auto& system = facts.system;
  const json settings = toJson(facts.settings);
  const json perf = orNull(facts.coreState, "perf");
  std::optional<contract::PerfSession> session;
  if (const json value = orNull(perf, "session"); value.is_object())
    session = contract::perfSessionFromJson(value);
  std::optional<contract::PerfSample> latest = facts.latestSample;
  if (const json value = orNull(perf, "latest"); value.is_object())
    latest = contract::perfSampleFromJson(value);

  json core;
  if (facts.coreState.is_object())
    core = {{"version", orNull(facts.coreState, "version")},
            {"capture", orNull(facts.coreState, "capture")},
            {"ring", orNull(facts.coreState, "ring")},
            {"recording", orNull(facts.coreState, "recording")},
            {"launchMode", facts.launchMode},
            {"perf", perf}};
  else
    core = {{"connected", false},
            {"launchMode", facts.launchMode},
            {"lastSession", facts.lastSession},
            {"fatal", facts.fatal.empty() ? json() : json(facts.fatal)}};

  return {{"generatedAt", isoTimestamp(nowMs())},
          {"app", {{"version", facts.appVersion}, {"packaged", facts.packaged}}},
          {"os",
           {{"platform", system.platform},
            {"release", system.release},
            {"version", system.version},
            {"arch", system.arch},
            {"uptimeSec", system.uptimeSec}}},
          {"cpu", {{"model", system.cpu}, {"logicalCores", system.logicalCores}}},
          {"memory", {{"totalMb", system.totalMb}, {"freeMb", system.freeMb}}},
          {"gpu", arrayOf(system.gpus, gpuJson)},
          {"displays", arrayOf(system.displays, displayJson)},
          {"settings",
           {{"capture", settings["capture"]},
            {"video", settings["video"]},
            {"replay", settings["replay"]},
            {"audioSources", facts.settings.audioSources.size()},
            {"app",
             {{"recordingPriority", facts.settings.app.recordingPriority},
              {"hardwareAcceleration", facts.settings.app.hardwareAcceleration}}}}},
          {"recordingPriority", toJson(facts.priority)},
          {"recordingPrioritySummary",
           policy::recordingPriorityDiagnostics(facts.priority, facts.launchMode, session, latest)},
          {"core", std::move(core)}};
}

json diagnosticsClips(const std::vector<contract::ClipRecord>& clips)
{
  json out = json::array();
  for (size_t i = 0; i < std::min(clips.size(), kRecentClips); ++i) {
    const auto& clip = clips[i];
    const auto number = [](const auto& value) { return value ? json(*value) : json(); };
    out.push_back({{"file", clipFileName(clip)},
                   {"createdAt", isoTimestamp(static_cast<int64_t>(clip.createdAt))},
                   {"durationMs", clip.durationMs},
                   {"source", clip.source},
                   {"game", number(clip.game)},
                   {"width", number(clip.width)},
                   {"height", number(clip.height)},
                   {"fps", number(clip.fps)},
                   {"lag", clip.lag ? toJson(*clip.lag) : json()}});
  }
  return out;
}

std::vector<ZipMember> diagnosticsMembers(const json& systemInfo, const json& clips, SessionLog& console, SessionLog& perf)
{
  const auto pretty = [](const json& value) { return value.dump(2, ' ', false, json::error_handler_t::replace); };
  std::vector<ZipMember> members = {
      {"README.txt", kReadme}, {"system-info.json", pretty(systemInfo)}, {"clips/recent-clips.json", pretty(clips)}};
  if (const auto size = console.flush())
    if (auto data = readNewest(console.path(), size)) {
      members.push_back({"logs/core-current.log", readableLog(*data)});
      members.push_back({"logs/developer-console-current.jsonl", std::move(*data)});
    }
  const auto addPrior = [&](const SessionLog& log, const std::string& name) {
    const auto files = log.prior();
    for (size_t i = 0; i < std::min(files.size(), kPriorSessions); ++i)
      if (auto data = readNewest(files[i]))
        members.push_back({name + "-previous-" + std::to_string(i + 1) + ".jsonl", std::move(*data)});
  };
  addPrior(console, "logs/developer-console");
  if (const auto size = perf.flush())
    if (auto data = readNewest(perf.path(), size))
      members.push_back({"perf/perf-current.jsonl", std::move(*data)});
  addPrior(perf, "perf/perf");
  return members;
}

std::string diagnosticsFileName()
{
  return "Shard-diagnostics-" + fileTimestamp(nowMs()) + ".zip";
}

std::string playbackReport(const std::string& appVersion, const platform::SystemInfo& system, const json& sample)
{
  if (!sample.is_object())
    throw std::runtime_error("Invalid playback sample");
  if (sample.dump(-1, ' ', false, json::error_handler_t::replace).size() > 16000)
    throw std::runtime_error("Invalid playback report");
  const json report = {
      {"report", "Shard playback diagnostics"},
      {"version", appVersion},
      {"platform", system.platform},
      {"os", system.version},
      {"gpuDevices", arrayOf(system.gpus, gpuJson)},
      {"displays", arrayOf(system.displays, displayJson)},
      {"playback", sample},
      {"note", "The playback section is what the player measured. No clip contents or file paths are included."}};
  return report.dump(2, ' ', false, json::error_handler_t::replace);
}

} // namespace shard::ui::services
