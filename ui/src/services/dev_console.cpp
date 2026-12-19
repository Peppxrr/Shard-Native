#include "services/dev_console.h"

#include "platform/threads.h"
#include "services/text.h"

#include <algorithm>

namespace shard::ui::services {

namespace fs = std::filesystem;
using contract::DevConsoleLine;

namespace {

constexpr int64_t kNoticeEvery = 1000;

bool wordByte(char c)
{
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

bool spaceByte(char c)
{
  return c == ' ' || (c >= '\t' && c <= '\r');
}

// "error:" at the start or after white space, not inside "mirror: x".
bool hasPrefixWord(std::string_view text, std::string_view word)
{
  for (size_t at = 0; (at = text.find(word, at)) != std::string_view::npos; ++at)
    if (at == 0 || spaceByte(text[at - 1]))
      return true;
  return false;
}

// "failed to open": the phrase as whole words, followed by what failed. Core
// snapshots contain fields such as failure_reason or hook_failed=false.
bool hasStatement(std::string_view text, std::string_view phrase)
{
  for (size_t at = 0; (at = text.find(phrase, at)) != std::string_view::npos; ++at) {
    size_t next = at + phrase.size();
    if ((at && wordByte(text[at - 1])) || next >= text.size() || !spaceByte(text[next]))
      continue;
    while (next < text.size() && spaceByte(text[next]))
      ++next;
    if (next < text.size() && wordByte(text[next]))
      return true;
  }
  return false;
}

} // namespace

std::string classifySeverity(const std::string& original)
{
  std::string text = original;
  for (char& c : text)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c + 32);
  const auto marker = [&](const char* word) { return text.find(word) != std::string::npos; };
  if (marker("[fatal]") || marker("[error]") || hasPrefixWord(text, "fatal:") || hasPrefixWord(text, "error:") ||
      hasStatement(text, "failed to") || hasStatement(text, "could not") || hasStatement(text, "unable to"))
    return "error";
  if (marker("[warn]") || marker("[warning]") || hasPrefixWord(text, "warn:") || hasPrefixWord(text, "warning:"))
    return "warn";
  if (marker("[debug]") || marker("[trace]") || hasPrefixWord(text, "debug:") || hasPrefixWord(text, "trace:"))
    return "debug";
  return "info";
}

std::string consoleSource(const DevConsoleLine& line)
{
  return line.level == "core" && line.stream ? "core." + *line.stream : line.level;
}

static std::string severityOf(const DevConsoleLine& line)
{
  return line.severity ? *line.severity : classifySeverity(line.text);
}

std::vector<DevConsoleLine> filterConsoleLines(const std::vector<DevConsoleLine>& lines, const ConsoleFilter& filter)
{
  const std::string query = lowerText(trimText(filter.text));
  std::vector<DevConsoleLine> out;
  for (const auto& line : lines) {
    if (line.id == 0)
      continue;
    if (!filter.source.empty() && !(filter.source == "core" ? line.level == "core" : consoleSource(line) == filter.source))
      continue;
    if (!filter.severity.empty() && severityOf(line) != filter.severity)
      continue;
    if (!query.empty() &&
        lowerText(line.text + "\n" + line.level + "\n" + line.stream.value_or("")).find(query) == std::string::npos)
      continue;
    out.push_back(line);
  }
  return out;
}

std::string consoleText(const std::vector<DevConsoleLine>& lines)
{
  std::string out;
  for (const auto& line : lines)
    out += (out.empty() ? "" : "\n") + isoTimestamp(static_cast<int64_t>(line.t)) + " [" + consoleSource(line) + "] [" +
           severityOf(line) + "] " + line.text;
  return out;
}

DevConsole::DevConsole(const std::string& logsDirectory, Worker& worker, Executor executor)
    : worker_(worker), executor_(std::move(executor)),
      log_({joinPath(logsDirectory, "developer-console"), "dev-console"}, worker, [this](const std::string& error) {
        DevConsoleLine line;
        line.level = "app";
        line.severity = "error";
        line.text = "Full-session logging stopped; export is incomplete: " + error;
        add(std::move(line), false);
      })
{
  if (const std::string error = log_.failure(); !error.empty())
    feed("app", "Full-session logging is unavailable: " + error, {}, "error");
}

void DevConsole::feed(const std::string& level, const std::string& text, const std::string& stream,
                      const std::string& severity)
{
  DevConsoleLine line;
  line.level = level;
  line.text = text;
  line.severity = severity.empty() ? classifySeverity(text) : severity;
  if (!stream.empty())
    line.stream = stream;
  add(std::move(line), true);
}

void DevConsole::add(DevConsoleLine line, bool write)
{
  line.t = static_cast<double>(nowMs());
  bool queue = false;
  {
    const std::lock_guard lock(mutex_);
    line.id = ++sequence_;
    // Inside the lock, so the file has the same order as the view.
    if (write)
      log_.append(toJson(line).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    history_.push_back(line);
    undelivered_.push_back(std::move(line));
    if (history_.size() > kMaxHistory) {
      history_.pop_front();
      ++dropped_;
      if (dropped_ == 1 || dropped_ - lastNotice_ >= kNoticeEvery) {
        lastNotice_ = dropped_;
        undelivered_.push_back(overflowNotice());
      }
    }
    queue = !std::exchange(deliveryQueued_, true);
  }
  // A short delay turns a burst of output into one update of the page.
  if (queue)
    worker_.after(std::chrono::milliseconds(50), [this, executor = executor_, weak = std::weak_ptr<int>(alive_)] {
      executor([this, weak] {
        if (weak.lock())
          deliver();
      });
    });
}

void DevConsole::deliver()
{
  std::vector<DevConsoleLine> batch;
  {
    const std::lock_guard lock(mutex_);
    batch.swap(undelivered_);
    deliveryQueued_ = false;
  }
  if (!batch.empty())
    lines.emit(batch);
}

DevConsoleLine DevConsole::overflowNotice() const
{
  DevConsoleLine line;
  line.id = 0;
  line.t = history_.empty() ? static_cast<double>(nowMs()) : history_.front().t;
  line.level = "app";
  line.severity = "warn";
  line.text = "The in-memory history limit removed " + withThousands(dropped_) +
              " older lines. Export the full session log to include all output since launch.";
  return line;
}

std::vector<DevConsoleLine> DevConsole::history() const
{
  const std::lock_guard lock(mutex_);
  std::vector<DevConsoleLine> out;
  out.reserve(history_.size() + 1);
  if (dropped_ > 0)
    out.push_back(overflowNotice());
  out.insert(out.end(), history_.begin(), history_.end());
  return out;
}

void DevConsole::clear()
{
  const std::lock_guard lock(mutex_);
  history_.clear();
  undelivered_.clear();
  dropped_ = lastNotice_ = 0;
}

std::string DevConsole::exportFileName()
{
  return "Shard-developer-console-" + fileTimestamp(nowMs()) + ".jsonl";
}

void DevConsole::exportTo(const std::string& destination)
{
  const auto failure = [](const std::string& reason) {
    return std::runtime_error("Could not export the full-session log: " + reason);
  };
  const fs::path source = toPath(log_.path()), target = toPath(destination);
  std::error_code ec;
  // Also true for a hard link or another spelling of the same path.
  if (fs::equivalent(source, target, ec))
    throw failure("Choose a different file so the active developer console session remains intact.");
  const auto size = log_.flush();
  if (!size)
    throw failure("The full-session log is incomplete: " + log_.failure());

  fs::path temporary = target;
  temporary.replace_filename(toPath("." + fromPath(target.filename()) + "." +
                                    std::to_string(platform::currentProcessId()) + "." + std::to_string(nowMs()) +
                                    ".tmp"));
  try {
    std::ifstream in(source, std::ios::binary);
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    std::vector<char> buffer(1 << 20);
    for (uintmax_t left = *size; left;) {
      in.read(buffer.data(), static_cast<std::streamsize>(std::min<uintmax_t>(left, buffer.size())));
      const std::streamsize read = in.gcount();
      if (read <= 0)
        throw std::runtime_error("the session log is shorter than expected");
      out.write(buffer.data(), read);
      left -= static_cast<uintmax_t>(read);
    }
    out.close();
    if (!out)
      throw std::runtime_error("the file cannot be written");
    fs::rename(temporary, target);
  } catch (const std::exception& e) {
    fs::remove(temporary, ec);
    throw failure(sanitizeUtf8(e.what()));
  }
}

} // namespace shard::ui::services
