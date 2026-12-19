#include "app/pages/console/log_view.h"

#include "services/dev_console.h"
#include "services/text.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <utility>

namespace shard::ui::app::console {

nlohmann::json toJson(const Filters& filters)
{
  return {{"source", filters.source}, {"severity", filters.severity}, {"text", filters.text}, {"bufferStats", filters.bufferStats}};
}

Filters filtersFrom(const nlohmann::json& json)
{
  Filters filters;
  if (!json.is_object())
    return filters;
  const auto text = [&](const char* name) {
    const auto it = json.find(name);
    return it != json.end() && it->is_string() ? it->get<std::string>() : std::string();
  };
  for (const SourceName& source : sourceNames())
    if (text("source") == source.id)
      filters.source = source.id;
  for (const char* severity : {"debug", "info", "warn", "error"})
    if (text("severity") == severity)
      filters.severity = severity;
  filters.text = text("text");
  const auto stats = json.find("bufferStats");
  filters.bufferStats = stats != json.end() && stats->is_boolean() && stats->get<bool>();
  return filters;
}

const std::vector<SourceName>& sourceNames()
{
  static const std::vector<SourceName> names = {{"", "All sources"}, {"core", "Capture core"}, {"core.stdout", "Core stdout"}, {"core.stderr", "Core stderr"},
                                                {"app", "App"},      {"rpc", "RPC"},           {"event", "Events"},            {"updates", "Updates"}};
  return names;
}

std::string sourceLabel(const Line& line)
{
  const std::string id = services::consoleSource(line);
  for (const SourceName& name : sourceNames())
    if (id == name.id)
      return name.label;
  return id;
}

std::string severityOf(const Line& line) { return line.severity ? *line.severity : services::classifySeverity(line.text); }

std::string rowText(const std::string& text)
{
  constexpr size_t kLongest = 800;
  std::string row = text.substr(0, kLongest);
  if (text.size() > kLongest) {
    while (!row.empty() && (static_cast<unsigned char>(row.back()) & 0xC0) == 0x80)
      row.pop_back(); // the rest of a cut character
    if (!row.empty() && static_cast<unsigned char>(row.back()) >= 0xC0)
      row.pop_back();
  }
  for (char& c : row)
    if (static_cast<unsigned char>(c) < ' ')
      c = ' ';
  return row;
}

std::string clockTime(double epochMs)
{
  const auto ms = static_cast<int64_t>(epochMs);
  const std::time_t seconds = ms / 1000;
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &seconds);
#else
  localtime_r(&seconds, &local);
#endif
  char text[32];
  std::snprintf(text, sizeof text, "%02d:%02d:%02d.%03d", local.tm_hour, local.tm_min, local.tm_sec, static_cast<int>(ms % 1000));
  return text;
}

void LogView::load(std::vector<Line> history)
{
  lines_.clear();
  visible_.clear();
  waiting_.clear();
  notice_.clear();
  append(std::move(history));
}

size_t LogView::add(const std::vector<Line>& lines)
{
  if (!paused_)
    return append(lines);
  waiting_.insert(waiting_.end(), lines.begin(), lines.end());
  if (waiting_.size() > kLimit)
    waiting_.erase(waiting_.begin(), waiting_.end() - static_cast<std::ptrdiff_t>(kLimit));
  return 0;
}

size_t LogView::append(std::vector<Line> lines)
{
  for (Line& line : lines) {
    if (line.id == 0) {
      notice_ = line.text;
      continue;
    }
    // The history and the first batch after it can have lines in common.
    if (line.id && *line.id > 0) {
      if (*line.id <= lastId_)
        continue;
      lastId_ = *line.id;
    } else {
      line.id = --ownId_;
    }
    lines_.push_back(std::move(line));
    if (matches(lines_.back()))
      visible_.push_back(&lines_.back());
  }
  size_t gone = 0;
  while (lines_.size() > kLimit) {
    if (!visible_.empty() && visible_.front() == &lines_.front()) {
      visible_.pop_front();
      ++gone;
    }
    lines_.pop_front();
  }
  return gone;
}

void LogView::clear()
{
  lines_.clear();
  visible_.clear();
  waiting_.clear();
  notice_.clear();
}

void LogView::setFilters(Filters filters)
{
  if (filters == filters_)
    return;
  filters_ = std::move(filters);
  visible_.clear();
  for (const Line& line : lines_)
    if (matches(line))
      visible_.push_back(&line);
}

size_t LogView::setPaused(bool paused)
{
  paused_ = paused;
  return paused ? 0 : append(std::exchange(waiting_, {}));
}

size_t LogView::find(int64_t id) const
{
  const auto it = std::find_if(visible_.begin(), visible_.end(), [id](const Line* line) { return line->id == id; });
  return static_cast<size_t>(it - visible_.begin());
}

std::vector<Line> LogView::matching() const
{
  std::vector<Line> out;
  out.reserve(visible_.size());
  for (const Line* line : visible_)
    out.push_back(*line);
  return out;
}

bool LogView::matches(const Line& line) const
{
  if (!filters_.bufferStats && line.text.starts_with("ring.stats "))
    return false;
  return !filters_.active() || !services::filterConsoleLines({line}, {filters_.source, filters_.severity, filters_.text}).empty();
}

// --- made-up output ----------------------------------------------------------

std::vector<Line> sampleLines(const std::string& scenario)
{
  std::vector<Line> lines;
  if (scenario == "empty")
    return lines;
  double now = 1'797'511'500'000.0 - 620'000;
  const auto add = [&](const char* level, const char* severity, std::string text, const char* stream = nullptr, double after = 140) {
    Line line;
    line.t = now += after;
    line.level = level;
    line.severity = severity;
    line.text = std::move(text);
    if (stream)
      line.stream = stream;
    lines.push_back(std::move(line));
  };
  add("app", "info", "Shard 0.2.0 started, data folder C:\\Users\\Sam\\AppData\\Roaming\\Shard");
  add("core", "info", "PORT 51873", "stdout");
  add("rpc", "debug", "connect ws://127.0.0.1:51873");
  add("rpc", "debug", "getState -> ok (3 ms)");
  add("core", "info", "[info] encoder: NVIDIA NVENC H.264, 2560x1440, 60 fps, 8000 kbps", "stderr");
  add("core", "info", "[info] audio: 3 sources, AAC 48000 Hz", "stderr");
  if (scenario == "core-failed") {
    add("core", "error", "[error] failed to create the capture device: 0x887A0004", "stderr");
    add("app", "error", "Capture core stopped with exit code 3. Starting it again in 2 seconds.");
    add("app", "error", "Capture core stopped with exit code 3 three times in a row. Giving up.");
    return lines;
  }
  add("event", "info", "gameSession {\"exe\":\"hollow_meridian.exe\",\"pid\":18244,\"primary\":true}");
  add("core", "info", "[info] game capture: shared texture 2560x1440 from hollow_meridian.exe (18244)", "stderr");
  for (int i = 0; i < 560; ++i) {
    add("event", "debug", "ring.stats {\"secondsBuffered\":" + std::to_string(i + 1) + ",\"mbUsed\":" + std::to_string(i) + "}", nullptr, 1000);
    if (i % 4 == 0)
      add("core", "info", "[info] health: 60.0 fps captured, 0 dropped, encode 2." + std::to_string(i % 9) + " ms, queue 0", "stderr", 12);
    if (i % 30 == 7) {
      add("rpc", "debug", "saveClip {\"seconds\":30} -> ok (412 ms)", nullptr, 20);
      add("event", "info", "clipSaved {\"path\":\"D:\\\\Clips\\\\Hollow Meridian\\\\Hollow Meridian 2026-12-17 13-4" + std::to_string(i / 60) + "-07.mp4\",\"durationSeconds\":30.0,\"sizeBytes\":31457280}", nullptr, 4);
    }
    if (i % 90 == 41)
      add("core", "warn", "[warn] encoder queue is full, 14 frames skipped in 2.0 s\n  gpu 99 %, encoder 71 %, copy 12 %\n  next report in 10 s", "stderr", 9);
    if (i == 300)
      add("updates", "info", "No update: 0.2.0 is the newest version", nullptr, 5);
    if (scenario == "problems" && i % 120 == 100)
      add("core", "error", "[error] failed to write D:\\Clips\\Hollow Meridian\\recording.mp4: there is not enough space on the disk", "stderr", 5);
  }
  return lines;
}

} // namespace shard::ui::app::console
