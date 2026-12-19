// Fan-out of one encode session to its consumers.
//
// The replay ring and the recorder always use the same encoder settings, so
// they share one hardware encode session instead of encoding every frame twice
// (the old core ran two NVENC sessions while recording). EncodeHub implements
// PacketSource; tests implement it with synthetic packets.
#pragma once

#include "media/packet.h"

#include <string>

namespace shard {

class PacketSink {
public:
  virtual ~PacketSink() = default;
  // Called from the video encoder thread and the audio thread, possibly
  // concurrently. Must not block: take a short mutex, enqueue, return. Within
  // one stream packets arrive in dts order; across streams they do not (video
  // trails audio by the encoder's latency).
  virtual void onPacket(const EncodedPacket& packet) = 0;
  // The session failed and no more packets will arrive. The sink stays
  // attached until it calls detach() from another thread.
  virtual void onSessionFailed(const std::string& message) = 0;
};

class PacketSource {
public:
  virtual ~PacketSource() = default;
  // Attach `sink`, starting the shared session when it is the first. `format`
  // receives the running session's stream description. The next video packet
  // delivered to this sink is a keyframe: the session forces one when already
  // running and earlier video packets are withheld from the new sink.
  virtual bool attach(PacketSink& sink, MediaFormat& format, std::string& error) = 0;
  // Returns after the last callback to `sink` has finished. The session stops
  // with its last sink. Detaching an unattached sink is a no-op.
  virtual void detach(PacketSink& sink) = 0;
  // Wait until everything captured before media time `mediaUs` has reached the
  // sinks, so a recording or clip does not lose what is still inside the
  // encoders (x264 holds over half a second). Gives up after `timeoutMs`, at
  // once when nothing is running. Never call it from onPacket().
  virtual bool waitDelivered(int64_t mediaUs, int timeoutMs) { (void)mediaUs; (void)timeoutMs; return true; }
};

} // namespace shard
