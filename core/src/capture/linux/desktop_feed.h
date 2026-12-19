// The one desktop picture of the process: portal session, PipeWire stream and
// the thread that looks after both. The sources for the desktop and for game
// windows share it, and it outlives them, because SourceManager rebuilds its
// sources after settings changes and wake-ups and a new session can mean a
// dialog.
#pragma once

#include "capture/linux/desktop_stream.h"
#include "capture/linux/video_stream.h"

#include <condition_variable>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace shard::capture {

class DesktopFeed {
public:
  static DesktopFeed& instance();
  ~DesktopFeed();

  // Where the restore token is kept. Before the first source.
  void setStateDirectory(const std::filesystem::path& directory);
  // What the GPU reads; used from the next stream on.
  void setImportFormats(std::vector<StreamFormat> formats);

  // ---- any thread but the render thread
  // What one source needs. `window`: kept while that window exists, even when
  // the source is hidden, so a minimized game does not cost the session.
  struct Demand {
    bool shown = false;
    uintptr_t window = 0;
  };
  void want(const void* source, const Demand& demand);
  void forget(const void* source);
  void setMonitor(int index);
  // The monitor the running session was asked for.
  int monitor() const;
  void restart();
  // Why there is no picture; "" while only the first one is missing.
  std::string reason() const;

  VideoStream& stream() { return stream_; }

private:
  DesktopFeed() = default;
  void run();

  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::thread thread_;
  bool stopping_ = false;
  std::filesystem::path tokenFile_;
  std::vector<StreamFormat> formats_;
  std::map<const void*, Demand> demands_;
  int monitor_ = 0;
  DesktopSession session_;

  VideoStream stream_;
};

} // namespace shard::capture
