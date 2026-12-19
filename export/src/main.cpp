// shard-export: runs one export job and exits. See export/PROTOCOL.md.
#include "encoders.h"
#include "export_job.h"
#include "platform.h"
#include "shard/export/protocol.h"
#include "shard/media/log.h"

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>

using namespace shard::exporter;

namespace {

constexpr int kExitOk = 0;
constexpr int kExitFailed = 1;
constexpr int kExitCancelled = 2;

std::mutex gOutput;
std::atomic<bool> gCancelled{false};

void send(const std::string& line)
{
  std::lock_guard lock(gOutput);
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fputc('\n', stdout);
  // Nobody listens any more: stop working for them.
  if (std::fflush(stdout) != 0)
    gCancelled = true;
}

// Ends when the app closes its side of the pipe, for example by crashing.
void watchInput(bool endCancels)
{
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.find("\"cancel\"") != std::string::npos)
      gCancelled = true;
  }
  if (endCancels)
    gCancelled = true;
}

// Repeats the latest progress, so the app can tell slow from stuck.
class Heartbeat {
public:
  Heartbeat()
      : thread_([this] {
          std::unique_lock lock(mutex_);
          while (!wake_.wait_for(lock, std::chrono::seconds(1), [this] { return stop_; })) {
            if (!latest_.empty() && !fresh_)
              send(latest_);
            fresh_ = false;
          }
        })
  {
  }
  ~Heartbeat()
  {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
  }
  void update(const std::string& line)
  {
    std::lock_guard lock(mutex_);
    latest_ = line;
    fresh_ = true;
    send(line);
  }

private:
  std::mutex mutex_;
  std::condition_variable wake_;
  std::string latest_;
  bool fresh_ = false;
  bool stop_ = false;
  std::thread thread_;
};

int run(const std::string& text, bool endCancels)
{
  ExportOutcome outcome;
  ExportJob job;
  try {
    job = jobFromJson(text);
  } catch (const std::exception& exception) {
    outcome.error = std::string("Export failed: ") + exception.what();
    send(toJson(outcome));
    return kExitFailed;
  }
  std::thread(watchInput, endCancels).detach(); // blocked in a read until the process ends
  {
    Heartbeat heartbeat;
    JobEvents events;
    events.update = [&](const ExportUpdate& update) { heartbeat.update(toJson(update)); };
    events.cancelled = [] { return gCancelled.load(std::memory_order_relaxed); };
    outcome = runExport(job, events);
  }
  send(toJson(outcome));
  return outcome.ok ? kExitOk : outcome.cancelled ? kExitCancelled : kExitFailed;
}

} // namespace

int main(int argc, char** argv)
{
  prepareStreams();
  shard::media::setLogSink([](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); });
  const std::string option = argc > 1 ? argv[1] : "";
  if (option == "--version") {
    std::printf("shard-export %s protocol %d\n", SHARD_VERSION, kProtocolVersion);
    return kExitOk;
  }
  lowerPriority();
  int code = kExitOk;
  if (option == "--encoders") {
    send(toJson(detectEncoders()));
  } else if (option == "--job" && argc > 2) {
    std::ifstream file(argv[2], std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    code = run(text, false);
  } else if (option.empty()) {
    std::string line;
    std::getline(std::cin, line);
    code = run(line, true);
  } else {
    std::fprintf(stderr, "usage: shard-export [--job <file> | --encoders | --version]\n"
                         "Reads a job from stdin otherwise, see PROTOCOL.md.\n");
    code = kExitFailed;
  }
  std::fflush(stdout);
  std::fflush(stderr);
  // Skips the destructors of GPU drivers, and the thread that still reads stdin.
  std::_Exit(code);
}
