#include "services/session_log.h"

#include "platform/threads.h"
#include "services/text.h"

#include <algorithm>

namespace shard::ui::services {

namespace fs = std::filesystem;

namespace {

struct LogFile {
  fs::path path;
  uintmax_t size = 0;
  fs::file_time_type modified;
};

std::vector<LogFile> logFiles(const std::string& directory, const std::string& prefix)
{
  std::vector<LogFile> files;
  std::error_code ec;
  for (fs::directory_iterator it(toPath(directory), ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = lowerText(fromPath(it->path().filename()));
    std::error_code fileError;
    if (name.rfind(prefix + "-", 0) != 0 || extension(name) != "jsonl" || !it->is_regular_file(fileError))
      continue;
    LogFile file{it->path(), it->file_size(fileError), it->last_write_time(fileError)};
    if (!fileError)
      files.push_back(std::move(file));
  }
  std::sort(files.begin(), files.end(), [](const LogFile& a, const LogFile& b) { return a.modified > b.modified; });
  return files;
}

} // namespace

SessionLog::SessionLog(SessionLogOptions options, Worker& worker, std::function<void(const std::string&)> failed)
    : options_(std::move(options)), worker_(worker), failed_(std::move(failed))
{
  std::error_code ec;
  fs::create_directories(toPath(options_.directory), ec);
  prune();
  path_ = joinPath(options_.directory, options_.prefix + "-" + fileTimestamp(nowMs()) + "-" +
                                           std::to_string(platform::currentProcessId()) + ".jsonl");
  file_.open(toPath(path_), std::ios::binary | std::ios::app);
  if (!file_)
    failure_ = ec ? ec.message() : "cannot create " + path_;
}

SessionLog::~SessionLog()
{
  worker_.runSync([this] {
    write();
    file_.close();
  });
}

void SessionLog::prune() const
{
  auto files = logFiles(options_.directory, options_.prefix);
  uintmax_t total = 0;
  for (const auto& file : files)
    total += file.size;
  // A file another instance still holds stays; it counts, but must not keep
  // older ones from going.
  size_t kept = files.size();
  while (!files.empty() && (kept > options_.priorFiles || total > options_.priorBytes)) {
    std::error_code ec;
    if (fs::remove(files.back().path, ec) && !ec) {
      total -= files.back().size;
      --kept;
    }
    files.pop_back();
  }
}

std::vector<std::string> SessionLog::prior() const
{
  std::vector<std::string> out;
  for (const auto& file : logFiles(options_.directory, options_.prefix)) {
    std::error_code ec;
    if (!fs::equivalent(file.path, toPath(path_), ec))
      out.push_back(fromPath(file.path));
  }
  return out;
}

std::string SessionLog::failure() const
{
  const std::lock_guard lock(mutex_);
  return failure_;
}

void SessionLog::append(const std::string& record)
{
  {
    const std::lock_guard lock(mutex_);
    if (!failure_.empty())
      return;
    pending_ += record;
    pending_ += '\n';
    accepted_ += record.size() + 1;
    if (writeQueued_)
      return;
    writeQueued_ = true;
  }
  worker_.post([this] { write(); });
}

void SessionLog::write()
{
  std::string text;
  {
    const std::lock_guard lock(mutex_);
    text.swap(pending_);
    writeQueued_ = false;
    if (!failure_.empty())
      return;
  }
  if (text.empty())
    return;
  file_.write(text.data(), static_cast<std::streamsize>(text.size()));
  file_.flush();
  if (!file_)
    fail("the log file cannot be written");
}

void SessionLog::fail(const std::string& error)
{
  {
    const std::lock_guard lock(mutex_);
    if (!failure_.empty())
      return;
    failure_ = error;
    pending_.clear();
  }
  if (failed_)
    failed_(error);
}

std::optional<uintmax_t> SessionLog::flush()
{
  uintmax_t size = 0;
  {
    const std::lock_guard lock(mutex_);
    size = accepted_;
  }
  if (worker_.onThread())
    write();
  else
    worker_.runSync([this] { write(); });
  const std::lock_guard lock(mutex_);
  return failure_.empty() ? std::optional(size) : std::nullopt;
}

} // namespace shard::ui::services
