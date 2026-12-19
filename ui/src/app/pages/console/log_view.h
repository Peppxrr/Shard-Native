// The lines the developer console shows: what came in, what the filters leave,
// and what is held back while the console is paused.
#pragma once

#include "services/app_services.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace shard::ui::app::console {

using Line = contract::DevConsoleLine;

struct Filters {
  std::string source, severity, text; // empty: all, as in services::ConsoleFilter
  // The core writes the state of its buffer twice per second. Nobody wants to
  // read past that, so it only shows on request.
  bool bufferStats = false;

  bool active() const { return !source.empty() || !severity.empty() || !text.empty(); }
  bool operator==(const Filters&) const = default;
};
nlohmann::json toJson(const Filters& filters);
Filters filtersFrom(const nlohmann::json& json);

struct SourceName {
  const char* id;
  const char* label;
};
const std::vector<SourceName>& sourceNames(); // "" = "All sources" first
std::string sourceLabel(const Line& line);    // "Core stderr"
std::string severityOf(const Line& line);

// One row: no line breaks, and not longer than a window is wide.
std::string rowText(const std::string& text);
std::string clockTime(double epochMs); // local time, "14:05:09.123"

class LogView {
public:
  static constexpr size_t kLimit = 20000;

  void load(std::vector<Line> history);
  // Returns how many lines went away at the top of the visible ones.
  size_t add(const std::vector<Line>& lines);
  // Forgets everything so far. The notice about dropped lines goes too.
  void clear();

  const Filters& filters() const { return filters_; }
  void setFilters(Filters filters);

  // While paused, new lines wait and nothing on screen moves.
  bool paused() const { return paused_; }
  size_t setPaused(bool paused); // as add()

  size_t size() const { return visible_.size(); }
  const Line& at(size_t index) const { return *visible_[index]; }
  // Where the line with this id is now, or size().
  size_t find(int64_t id) const;
  std::vector<Line> matching() const;

  size_t total() const { return lines_.size(); }
  size_t waiting() const { return waiting_.size(); }
  // From the service once it had to drop old lines, else empty.
  const std::string& notice() const { return notice_; }

private:
  bool matches(const Line& line) const;
  size_t append(std::vector<Line> lines);

  // A deque keeps its elements in place while lines come at the end and go at
  // the front, so the visible ones can point to them.
  std::deque<Line> lines_;
  std::deque<const Line*> visible_;
  std::vector<Line> waiting_;
  int64_t lastId_ = 0, ownId_ = 0;
  Filters filters_;
  std::string notice_;
  bool paused_ = false;
};

// Made-up output for pictures and sample runs. The lines have no ids.
std::vector<Line> sampleLines(const std::string& scenario);

} // namespace shard::ui::app::console
