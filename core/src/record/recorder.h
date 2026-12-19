// Manual recording to fragmented MP4.
//
// A PacketSink on the same encode session as the replay ring. Packets are
// queued (bounded) to a writer thread; a slow disk never blocks the encoder.
// Behaviour source: the old core/src/recorder.cpp and docs/CAPTURE.md
// "Recording and muxing". The core never touches the library database: the app
// imports the file after recording.state {active:false}.
#pragma once

#include "config.h"
#include "events.h"
#include "lag_source.h"
#include "media/packet_source.h"

#include <memory>
#include <mutex>
#include <string>

namespace shard {

class Recorder {
public:
  Recorder(PacketSource& source, Config& config, Events& events);
  ~Recorder();

  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  bool start();
  // Finalizes in the background and then emits recording.state inactive.
  void stop();
  // Stop and block until the file is finalized. Timeout-bounded.
  void stopAndWait(int timeoutMs = 10000);
  // Hold across video-pipeline resets to serialize the auto-record thread with
  // RPC.
  std::unique_lock<std::recursive_mutex> lockLifecycle();
  // Stops and finalizes before a reset; false when it could not finish in time.
  bool prepareVideoReset();
  // Why a recording ended that nobody stopped: the video pipeline was reset or
  // its encoder failed, or the PC was asleep. The caller continues it in a new
  // file with start(). Forgotten by start(), stop() and after a minute.
  enum class Interruption { None, Reset, Pause };
  Interruption interruption() const;
  // True until the file is finalized.
  bool active() const;
  // Active and not asked to stop.
  bool recording() const;
  // Path of the in-progress file (empty when inactive).
  std::string currentPath() const;

  void setLagSource(const LagSource* lag);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace shard
