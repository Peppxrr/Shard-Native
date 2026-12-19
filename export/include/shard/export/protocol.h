// Talking to the shard-export worker: the job and its answers, and a client
// that runs the worker as a child process. The wire format is described in
// export/PROTOCOL.md.
#pragma once

#include "shard/contract/settings.h"
#include "shard/media/types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::exporter {

inline constexpr int kProtocolVersion = 1;

struct ExportEncoderInfo {
  std::string id; // a value of export.encoder: "h264_nvenc", "libx264", ...
  std::string label;
  std::string codec;  // "h264" | "hevc" | "av1"
  std::string vendor; // "nvidia" | "amd" | "intel" | "cpu"
  bool hardware = false;
  bool preferred = false; // what "auto" picks
  bool operator==(const ExportEncoderInfo&) const = default;
};

struct ExportJob {
  std::string id; // names the temporary file: letters, digits, '-' and '_'
  std::string input; // UTF-8 paths
  std::string outputDir; // created when missing
  media::TimelinePlan plan;
  contract::ExportSettings settings;
  // For tests and benchmarks: "auto" | "copy" | "smart" | "gpu" |
  // "hwdecode" | "software". Anything but "auto" fails instead of falling
  // back to another way.
  std::string method = "auto";
};

struct ExportUpdate {
  std::string phase; // "Preparing export" | "Encoding" | "Encoding · retry 2" | ...
  double percent = 0; // of the current attempt, never falls within one
  double elapsedSec = 0; // timeline seconds done
  double totalSec = 0;
  std::optional<double> etaSec; // estimated time left in this attempt
  int attempt = 1;
};

struct ExportOutcome {
  bool ok = false;
  bool cancelled = false;
  std::string error; // for the user, when not ok
  std::string path;
  double sizeMb = 0;
  bool overTarget = false; // always false for a finished export
  std::string method;  // "copy" | "smart" | "gpu" | "hwdecode" | "software"
  std::string encoder; // "" for copies
  int width = 0;
  int height = 0;
  int attempts = 0;
  double tookSec = 0;
  // Faster ways that did not work, oldest first, for the log.
  std::vector<std::string> fallbacks;
};

// Wire format. The parsers throw std::runtime_error with a readable message.
std::string toJson(const ExportJob& job);
ExportJob jobFromJson(const std::string& text);
std::string toJson(const ExportUpdate& update);
std::string toJson(const ExportOutcome& outcome);
std::string toJson(const std::vector<ExportEncoderInfo>& encoders);

struct WorkerMessage {
  enum class Type { Update, Outcome, Encoders, Other } type = Type::Other;
  ExportUpdate update;
  ExportOutcome outcome;
  std::vector<ExportEncoderInfo> encoders;
};
WorkerMessage messageFromJson(const std::string& line);

// The worker's unfinished output. It never carries a video extension, so the
// library does not pick it up.
std::string temporaryName(const std::string& jobId);

// Runs one export at a time in a worker process. The callbacks come from the
// client's own thread; `done` comes exactly once per started export, also when
// the worker crashes or hangs, and leaves no temporary file behind.
class ExportClient {
public:
  struct Events {
    std::function<void(const ExportUpdate&)> update;
    std::function<void(const ExportOutcome&)> done;
    std::function<void(const std::string&)> log; // the worker's stderr, by line
  };

  // UTF-8 path of the shard-export executable.
  ExportClient(std::string worker, Events events);
  ~ExportClient(); // cancels and waits for the worker

  // An empty job.id is filled in. False with `error` when one is running
  // already or the worker cannot be started; `done` is not called then.
  bool start(ExportJob job, std::string& error);
  // `done` follows with cancelled set, after at most a few seconds.
  void cancel();
  bool busy() const;

  // Which encoders work on this PC, CPU encoders included. Takes up to a few
  // seconds; not for the UI thread.
  static bool listEncoders(const std::string& worker, std::vector<ExportEncoderInfo>& encoders, std::string& error);

private:
  struct Run;
  std::string worker_;
  Events events_;
  std::shared_ptr<Run> run_;
};

} // namespace shard::exporter
