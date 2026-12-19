// RAM replay ring.
//
// A PacketSink that keeps keyframe-anchored encoded packets in RAM within time
// (replay.maxSeconds) and byte (replay.maxMb) caps, plus decode preroll beyond
// the visible history. save() snapshots the tail and muxes it on a dedicated
// worker. Behaviour source: the old core/src/replay_ring.cpp and
// docs/CAPTURE.md "Replay ring".
//
// Packet and request timestamps share the media clock (media/clock.h), so the
// old delivery-delay estimation is gone: a request made at T ends at media
// time T, waits (bounded) until video up to T was encoded, and never ends
// after the newest video.
#pragma once

#include "config.h"
#include "events.h"
#include "lag_source.h"
#include "media/packet_source.h"

#include <cstdint>
#include <memory>

namespace shard {

class ReplayRing {
public:
  ReplayRing(PacketSource& source, Config& config, Events& events);
  ~ReplayRing();

  ReplayRing(const ReplayRing&) = delete;
  ReplayRing& operator=(const ReplayRing&) = delete;

  // Attach to the encode session and begin buffering.
  bool start();
  void stop();
  // Tear down and re-create (encoder/video setting changes). Drops history.
  void restart();

  // Live capture-activity signal from the source watchdog: buffer while true;
  // after the stop delay (config.game.graceSeconds) of false, stop and free RAM; start again
  // when capture returns.
  void setCaptureActive(bool active);
  void setStopDelay(int seconds);

  // Queue a save of the last durationSec (0 = everything buffered). Returns the
  // request id, or 0 when no replay buffer is running. An accepted request
  // emits "clip.queued" at once and ends with exactly one "clip.saved",
  // "clip.dropped" or "error" carrying the same id, also across stop().
  uint64_t save(int durationSec);

  // Apply changed replay.maxSeconds / replay.maxMb without losing history.
  void updateCaps();
  void getStats(int& secondsBuffered, double& mbUsed) const;

  bool active() const;
  bool muxing() const;

  void setLagSource(const LagSource* lag);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace shard
