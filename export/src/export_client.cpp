#include "shard/export/protocol.h"

#include "child_process.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <future>
#include <mutex>
#include <random>
#include <thread>

namespace shard::exporter {

namespace {

using Clock = std::chrono::steady_clock;

// The worker repeats its progress every second, so silence means it hangs.
constexpr auto kSilenceLimit = std::chrono::seconds(45);
constexpr auto kCancelLimit = std::chrono::seconds(4);
constexpr auto kListLimit = std::chrono::seconds(20);

std::string newJobId()
{
  std::random_device random;
  char text[24];
  snprintf(text, sizeof text, "%08x%08x", static_cast<unsigned>(random()), static_cast<unsigned>(random()));
  return text;
}

std::filesystem::path pathFromUtf8(const std::string& path)
{
  return std::filesystem::path(std::u8string(path.begin(), path.end()));
}

// Splits a stream into lines and hands them over.
template <class Read, class Line>
void readLines(const Read& read, const Line& onLine)
{
  std::string pending;
  char buffer[4096];
  while (const int count = read(buffer, static_cast<int>(sizeof buffer))) {
    pending.append(buffer, static_cast<size_t>(count));
    size_t start = 0;
    for (size_t end; (end = pending.find('\n', start)) != std::string::npos; start = end + 1) {
      std::string line = pending.substr(start, end - start);
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (!line.empty())
        onLine(std::move(line));
    }
    pending.erase(0, start);
  }
  if (!pending.empty())
    onLine(std::move(pending));
}

} // namespace

struct ExportClient::Run {
  std::mutex mutex;
  std::condition_variable wake;
  std::deque<std::string> lines;
  bool outputEnded = false;
  bool cancelRequested = false;
  bool finished = false;
  std::thread thread;

  // Runs the worker until it ends. `onLine` sees its stdout, on this thread.
  // Returns an error when it had to be stopped or ended badly.
  template <class OnLine, class OnLog>
  std::string supervise(ChildProcess& child, Clock::duration silenceLimit, const OnLine& onLine, const OnLog& onLog)
  {
    std::thread output([&] {
      readLines([&](char* buffer, int size) { return child.readOutput(buffer, size); },
                [&](std::string line) {
                  std::lock_guard lock(mutex);
                  lines.push_back(std::move(line));
                  wake.notify_all();
                });
      std::lock_guard lock(mutex);
      outputEnded = true;
      wake.notify_all();
    });
    std::thread errors([&] {
      readLines([&](char* buffer, int size) { return child.readError(buffer, size); },
                [&](const std::string& line) { onLog(line); });
    });
    std::string problem;
    bool cancelSent = false;
    auto deadline = Clock::now() + silenceLimit;
    std::unique_lock lock(mutex);
    while (!outputEnded || !lines.empty()) {
      const bool timedOut = !wake.wait_until(lock, deadline, [&] {
        return !lines.empty() || outputEnded || (cancelRequested && !cancelSent);
      });
      if (timedOut) {
        problem = cancelSent ? "cancelled" : "The export worker stopped responding";
        lock.unlock();
        child.kill();
        lock.lock();
        deadline = Clock::now() + std::chrono::hours(1); // the pipe closes now
        continue;
      }
      if (cancelRequested && !cancelSent) {
        cancelSent = true;
        deadline = Clock::now() + kCancelLimit;
        lock.unlock();
        child.write("{\"type\":\"cancel\"}\n");
        lock.lock();
      }
      while (!lines.empty()) {
        const std::string line = std::move(lines.front());
        lines.pop_front();
        if (!cancelSent)
          deadline = Clock::now() + silenceLimit;
        lock.unlock();
        onLine(line);
        lock.lock();
      }
    }
    lock.unlock();
    output.join();
    errors.join();
    const int code = child.wait();
    if (problem.empty() && code != 0)
      problem = "The export worker ended unexpectedly (code " + std::to_string(code) + ")";
    return problem;
  }
};

ExportClient::ExportClient(std::string worker, Events events) : worker_(std::move(worker)), events_(std::move(events))
{
}

ExportClient::~ExportClient()
{
  cancel();
  if (!run_ || !run_->thread.joinable())
    return;
  if (run_->thread.get_id() == std::this_thread::get_id())
    run_->thread.detach();
  else
    run_->thread.join();
}

bool ExportClient::busy() const
{
  if (!run_)
    return false;
  std::lock_guard lock(run_->mutex);
  return !run_->finished;
}

bool ExportClient::start(ExportJob job, std::string& error)
{
  if (busy()) {
    error = "An export is already running";
    return false;
  }
  if (run_ && run_->thread.joinable()) {
    // `done` may start the next export right away.
    if (run_->thread.get_id() == std::this_thread::get_id())
      run_->thread.detach();
    else
      run_->thread.join();
  }
  if (job.id.empty())
    job.id = newJobId();
  run_ = std::make_shared<Run>();
  std::promise<std::string> startResult;
  std::future<std::string> started = startResult.get_future();
  run_->thread = std::thread([run = run_, worker = worker_, events = events_, job = std::move(job),
                              startResult = std::move(startResult)]() mutable {
    std::string startError;
    std::unique_ptr<ChildProcess> child = ChildProcess::start(worker, "", startError);
    const bool running = child != nullptr;
    if (!running) {
      std::lock_guard lock(run->mutex);
      run->finished = true;
    }
    startResult.set_value(startError);
    if (!running)
      return;
    child->write(toJson(job) + "\n");
    ExportOutcome outcome;
    bool answered = false;
    const std::string problem = run->supervise(
        *child, kSilenceLimit,
        [&](const std::string& line) {
          try {
            const WorkerMessage message = messageFromJson(line);
            if (message.type == WorkerMessage::Type::Update && events.update) {
              events.update(message.update);
            } else if (message.type == WorkerMessage::Type::Outcome) {
              outcome = message.outcome;
              answered = true;
            }
          } catch (const std::exception& exception) {
            if (events.log)
              events.log(std::string("unreadable answer from the export worker: ") + exception.what());
          }
        },
        [&](const std::string& line) {
          if (events.log)
            events.log(line);
        });
    child.reset();
    if (!answered) {
      std::lock_guard lock(run->mutex);
      outcome = {};
      outcome.cancelled = run->cancelRequested;
      outcome.error = run->cancelRequested ? "Export cancelled"
                      : problem.empty()    ? "The export worker ended without a result"
                                           : problem;
    }
    // A worker that was killed or crashed could not clean up after itself.
    std::error_code ignored;
    std::filesystem::remove(pathFromUtf8(job.outputDir) / temporaryName(job.id), ignored);
    {
      std::lock_guard lock(run->mutex);
      run->finished = true;
    }
    if (events.done)
      events.done(outcome);
  });
  error = started.get();
  return error.empty();
}

void ExportClient::cancel()
{
  if (!run_)
    return;
  std::lock_guard lock(run_->mutex);
  run_->cancelRequested = true;
  run_->wake.notify_all();
}

bool ExportClient::listEncoders(const std::string& worker, std::vector<ExportEncoderInfo>& encoders, std::string& error)
{
  std::unique_ptr<ChildProcess> child = ChildProcess::start(worker, "--encoders", error);
  if (!child)
    return false;
  bool answered = false;
  Run run;
  const std::string problem = run.supervise(
      *child, kListLimit,
      [&](const std::string& line) {
        try {
          const WorkerMessage message = messageFromJson(line);
          if (message.type == WorkerMessage::Type::Encoders) {
            encoders = message.encoders;
            answered = true;
          }
        } catch (const std::exception&) {
        }
      },
      [](const std::string&) {});
  if (!answered)
    error = problem.empty() ? "The export worker gave no answer" : problem;
  return answered;
}

} // namespace shard::exporter
