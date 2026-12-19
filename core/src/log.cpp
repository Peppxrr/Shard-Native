#include "log.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace shard {

namespace {

// Bounded so a reader that stops draining stderr costs memory, not capture.
constexpr size_t kMaxQueuedBytes = 4 * 1024 * 1024;

struct LogState {
  std::mutex mutex;
  std::condition_variable cv;
  std::deque<std::string> lines;
  size_t bytes = 0;
  uint64_t dropped = 0;
  bool running = false;
  bool stopping = false;
  std::thread writer;
};

// Intentionally leaked: late static destructors may still log, and a joinable
// std::thread must never be destroyed implicitly.
LogState& state()
{
  static LogState* instance = new LogState();
  return *instance;
}

void writeLine(const std::string& line)
{
  std::fwrite(line.data(), 1, line.size(), stderr);
  std::fputc('\n', stderr);
}

void writerLoop()
{
  auto& s = state();
  std::deque<std::string> batch;
  for (;;) {
    uint64_t dropped = 0;
    {
      std::unique_lock<std::mutex> lock(s.mutex);
      s.cv.wait(lock, [&] { return s.stopping || !s.lines.empty(); });
      if (s.lines.empty() && s.stopping)
        break;
      batch.swap(s.lines);
      s.bytes = 0;
      dropped = std::exchange(s.dropped, 0);
    }
    if (dropped)
      std::fprintf(stderr, "[log][warn] dropped %llu diagnostic lines while stderr was not being read\n",
                   static_cast<unsigned long long>(dropped));
    for (const auto& line : batch)
      writeLine(line);
    std::fflush(stderr);
    batch.clear();
  }
}

std::string vformat(const char* format, va_list args)
{
  va_list measure;
  va_copy(measure, args);
  const int length = std::vsnprintf(nullptr, 0, format, measure);
  va_end(measure);
  if (length < 0)
    return "[log][error] could not format diagnostic message";
  std::string text(static_cast<size_t>(length), '\0');
  va_list write;
  va_copy(write, args);
  std::vsnprintf(text.data(), text.size() + 1, format, write);
  va_end(write);
  return text;
}

} // namespace

void logStart()
{
  auto& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (s.running)
    return;
  s.stopping = false;
  s.running = true;
  s.writer = std::thread(writerLoop);
}

void logStop()
{
  auto& s = state();
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.running || s.stopping)
      return;
    s.stopping = true;
  }
  s.cv.notify_all();
  s.writer.join();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.running = false;
  s.stopping = false;
}

void logLine(std::string line)
{
  if (!line.empty() && line.back() == '\n')
    line.pop_back();
  auto& s = state();
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.running || s.stopping) {
      // Before startup or during final teardown: keep ordering, write now.
      writeLine(line);
      std::fflush(stderr);
      return;
    }
    if (s.bytes + line.size() + 1 > kMaxQueuedBytes) {
      ++s.dropped;
      return;
    }
    s.bytes += line.size() + 1;
    s.lines.push_back(std::move(line));
  }
  s.cv.notify_one();
}

void logFormat(const char* format, ...)
{
  va_list args;
  va_start(args, format);
  std::string text = vformat(format, args);
  va_end(args);
  logLine(std::move(text));
}

} // namespace shard
