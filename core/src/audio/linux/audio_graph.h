// PipeWire's graph as Shard needs it: devices, the streams applications play,
// and which of them reach a device. Fed by pipewire_backend.cpp; no PipeWire
// headers, so the tests run on every platform.
#pragma once

#include "audio/capture_backend.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace shard::audio::pipewire {

// A property of a PipeWire object, null when it has none of that name.
using Properties = std::function<const char*(const char* key)>;

struct Device {
  std::string id; // node.name: stable across restarts, unlike ids and serials
  std::string name;
  bool input = false;
};

struct Link {
  uint32_t outputPort = 0, inputPort = 0;
  uint32_t outputNode = 0, inputNode = 0;
  auto operator<=>(const Link&) const = default;
};

class Graph {
public:
  // Registry events. True when something Shard looks at changed.
  bool add(uint32_t id, std::string_view type, const Properties& properties);
  bool remove(uint32_t id);
  // A node's full properties and state, which only a bound node reports.
  bool describe(uint32_t node, const Properties& properties, bool running);
  // "default.audio.sink" and "default.audio.source" of the metadata object.
  bool setDefault(std::string_view key, const char* json);

  // Type names without the "PipeWire:Interface:" prefix.
  static bool wantsDescription(std::string_view type, const Properties& properties);

  std::vector<Device> devices() const;
  // Node name of a configured device: "default" becomes the current one, and
  // ids the old app stored (PulseAudio names, monitors with ".monitor") lose
  // their suffix. Empty when there is no default.
  std::string deviceName(const std::string& configured, bool input) const;
  // The device as the scanner reports it, with every process playing on it.
  SessionScan sessionsOn(const std::string& configured, const std::vector<AudioProcess>& processes) const;

  // Streams that belong to one of `pids`.
  std::vector<uint32_t> streamsOf(const std::vector<uint32_t>& pids, const std::vector<AudioProcess>& processes) const;
  // Streams a capture of applications has to hear: ProcessTree, AppWindow and
  // ExceptProcessTree. Other kinds have none.
  std::vector<uint32_t> streamsFor(const StreamSpec& spec, const std::vector<AudioProcess>& processes) const;
  // The connections that bring `streams` to the two input ports of `capture`.
  // Empty until those ports exist.
  std::vector<Link> linksTo(uint32_t capture, const std::vector<uint32_t>& streams) const;

private:
  struct Node {
    std::string name, description, mediaClass;
    uint32_t client = 0;
    uint32_t pid = 0; // as the application says, possibly from inside a sandbox
    std::string binary;
    bool running = false;
  };
  struct Port {
    uint32_t node = 0;
    bool output = false, monitor = false;
    std::string channel;
  };

  static bool playsAudio(const Node& node);
  uint32_t ownerOf(const Node& node, const std::vector<AudioProcess>& processes) const;
  bool reaches(uint32_t from, uint32_t to) const;

  std::map<uint32_t, Node> nodes_;
  std::map<uint32_t, Port> ports_;
  std::map<uint32_t, uint32_t> clientPids_;
  std::map<uint32_t, Link> links_;
  std::string defaultSink_, defaultSource_;
};

// Media clock position, in samples, of the first frame of a buffer.
// `cycleNs`: when the graph produced it. `delayNs`: how long ago the device
// recorded it, for microphones.
double captureStart(int64_t cycleNs, int64_t delayNs, uint32_t frames, bool microphone);

} // namespace shard::audio::pipewire
