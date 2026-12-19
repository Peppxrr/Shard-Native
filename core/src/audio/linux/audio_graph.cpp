#include "audio/linux/audio_graph.h"

#include <algorithm>
#include <cstdlib>
#include <set>
#include <tuple>

namespace shard::audio::pipewire {

namespace {

std::string text(const Properties& properties, const char* key)
{
  const char* value = properties(key);
  return value ? value : "";
}

uint32_t number(const Properties& properties, const char* key)
{
  const char* value = properties(key);
  return value ? static_cast<uint32_t>(std::strtoul(value, nullptr, 10)) : 0;
}

std::string lower(std::string value)
{
  for (char& c : value)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return value;
}

// "Audio/Duplex" is a card that only exists as one node for both directions.
bool isSink(const std::string& mediaClass) { return mediaClass == "Audio/Sink" || mediaClass == "Audio/Duplex"; }
bool isSource(const std::string& mediaClass)
{
  return mediaClass == "Audio/Source" || mediaClass == "Audio/Source/Virtual" || mediaClass == "Audio/Duplex";
}

enum class Side { Left, Right, Both };
Side sideOf(const std::string& channel, size_t index, size_t count)
{
  if (channel == "FL" || channel == "SL" || channel == "RL" || channel == "FLC" || channel == "RLC")
    return Side::Left;
  if (channel == "FR" || channel == "SR" || channel == "RR" || channel == "FRC" || channel == "RRC")
    return Side::Right;
  if (channel.starts_with("AUX") || channel.empty() || channel == "UNK")
    return count == 1 ? Side::Both : index % 2 ? Side::Right : Side::Left;
  return Side::Both; // MONO, FC, RC, LFE
}

} // namespace

bool Graph::playsAudio(const Node& node) { return node.mediaClass == "Stream/Output/Audio"; }

bool Graph::wantsDescription(std::string_view type, const Properties& properties)
{
  return type == "Node" && text(properties, "media.class") == "Stream/Output/Audio";
}

bool Graph::add(uint32_t id, std::string_view type, const Properties& properties)
{
  if (type == "Node") {
    Node node;
    node.mediaClass = text(properties, "media.class");
    node.name = text(properties, "node.name");
    node.description = text(properties, "node.description");
    if (node.description.empty())
      node.description = text(properties, "node.nick");
    node.client = number(properties, "client.id");
    nodes_[id] = std::move(node);
    return true;
  }
  if (type == "Port") {
    Port port;
    port.node = number(properties, "node.id");
    port.output = text(properties, "port.direction") == "out";
    port.monitor = text(properties, "port.monitor") == "true";
    port.channel = text(properties, "audio.channel");
    ports_[id] = std::move(port);
    return true;
  }
  if (type == "Link") {
    links_[id] = {number(properties, "link.output.port"), number(properties, "link.input.port"),
                  number(properties, "link.output.node"), number(properties, "link.input.node")};
    return true;
  }
  if (type == "Client") {
    clientPids_[id] = number(properties, "pipewire.sec.pid");
    return true;
  }
  return false;
}

bool Graph::remove(uint32_t id)
{
  return nodes_.erase(id) + ports_.erase(id) + links_.erase(id) + clientPids_.erase(id) > 0;
}

bool Graph::describe(uint32_t id, const Properties& properties, bool running)
{
  const auto it = nodes_.find(id);
  if (it == nodes_.end())
    return false;
  Node& node = it->second;
  const uint32_t pid = number(properties, "application.process.id");
  const std::string binary = lower(text(properties, "application.process.binary"));
  const bool changed = node.running != running || (pid && node.pid != pid) || (!binary.empty() && node.binary != binary);
  node.running = running;
  if (pid)
    node.pid = pid;
  if (!binary.empty())
    node.binary = binary;
  return changed;
}

bool Graph::setDefault(std::string_view key, const char* json)
{
  std::string* target = key == "default.audio.sink" ? &defaultSink_ : key == "default.audio.source" ? &defaultSource_ : nullptr;
  if (!target)
    return false;
  std::string name;
  if (json)
    if (const auto value = nlohmann::json::parse(json, nullptr, false); value.is_object())
      if (const auto it = value.find("name"); it != value.end() && it->is_string())
        name = it->get<std::string>();
  if (*target == name)
    return false;
  *target = std::move(name);
  return true;
}

std::vector<Device> Graph::devices() const
{
  std::vector<Device> out;
  const auto collect = [&](bool input) {
    const size_t first = out.size();
    for (const auto& [id, node] : nodes_)
      if (!node.name.empty() && (input ? isSource(node.mediaClass) : isSink(node.mediaClass)))
        out.push_back({node.name, node.description.empty() ? node.name : node.description, input});
    std::sort(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(),
              [](const Device& a, const Device& b) { return std::tie(a.name, a.id) < std::tie(b.name, b.id); });
  };
  collect(false);
  collect(true);
  return out;
}

std::string Graph::deviceName(const std::string& configured, bool input) const
{
  if (configured.empty() || configured == "default")
    return input ? defaultSource_ : defaultSink_;
  constexpr std::string_view kMonitor = ".monitor";
  if (!input && configured.size() > kMonitor.size() && configured.ends_with(kMonitor))
    return configured.substr(0, configured.size() - kMonitor.size());
  return configured;
}

uint32_t Graph::ownerOf(const Node& node, const std::vector<AudioProcess>& processes) const
{
  const auto byPid = [&](uint32_t pid) {
    const auto it = std::find_if(processes.begin(), processes.end(), [&](const AudioProcess& p) { return p.pid == pid; });
    return pid && it != processes.end() ? &*it : nullptr;
  };
  const AudioProcess* claimed = byPid(node.pid);
  if (claimed && (node.binary.empty() || claimed->exe == node.binary))
    return claimed->pid;
  if (!node.binary.empty()) {
    // Flatpak applications report the process number they see inside their
    // sandbox. Their program name leads to the real one: the outermost process
    // of that name.
    for (const auto& process : processes) {
      const AudioProcess* parent = byPid(process.parentPid);
      if (process.exe == node.binary && !(parent && parent->exe == process.exe))
        return process.pid;
    }
  }
  if (claimed) // Wine reports its loader's name, the process list the game's
    return claimed->pid;
  // Programs that speak PipeWire themselves. For the PulseAudio ones this would
  // be the sound server, which is why it comes last.
  const auto client = clientPids_.find(node.client);
  return client != clientPids_.end() && byPid(client->second) ? client->second : 0;
}

bool Graph::reaches(uint32_t from, uint32_t to) const
{
  // Effects like EasyEffects sit between a stream and the device.
  std::set<uint32_t> seen{from};
  std::vector<uint32_t> open{from};
  while (!open.empty()) {
    const uint32_t node = open.back();
    open.pop_back();
    if (node == to)
      return true;
    for (const auto& [id, link] : links_)
      if (link.outputNode == node && seen.insert(link.inputNode).second)
        open.push_back(link.inputNode);
  }
  return false;
}

SessionScan Graph::sessionsOn(const std::string& configured, const std::vector<AudioProcess>& processes) const
{
  SessionScan scan;
  const std::string name = deviceName(configured, false);
  const auto sink = std::find_if(nodes_.begin(), nodes_.end(), [&](const auto& entry) {
    return isSink(entry.second.mediaClass) && entry.second.name == name;
  });
  if (name.empty() || sink == nodes_.end()) {
    scan.status = SessionScan::Status::EndpointGone;
    scan.reason = name.empty() ? "no_default_device" : "device_absent";
    return scan;
  }
  scan.status = SessionScan::Status::Available;
  scan.endpointId = name;
  scan.endpointName = sink->second.description;
  const auto addOnce = [](std::vector<uint32_t>& list, uint32_t pid) {
    if (std::find(list.begin(), list.end(), pid) == list.end())
      list.push_back(pid);
  };
  for (const auto& [id, node] : nodes_) {
    if (!playsAudio(node) || !reaches(id, sink->first))
      continue;
    const uint32_t pid = ownerOf(node, processes);
    if (!pid)
      continue;
    addOnce(scan.sessions.pids, pid);
    if (node.running)
      addOnce(scan.sessions.activePids, pid);
  }
  return scan;
}

std::vector<uint32_t> Graph::streamsOf(const std::vector<uint32_t>& pids, const std::vector<AudioProcess>& processes) const
{
  std::vector<uint32_t> out;
  for (const auto& [id, node] : nodes_) {
    if (!playsAudio(node))
      continue;
    const uint32_t owner = ownerOf(node, processes);
    if (owner && std::find(pids.begin(), pids.end(), owner) != pids.end())
      out.push_back(id);
  }
  return out;
}

std::vector<uint32_t> Graph::streamsFor(const StreamSpec& spec, const std::vector<AudioProcess>& processes) const
{
  std::vector<uint32_t> pids;
  const auto heard = [&](uint32_t pid) { return pid && std::find(pids.begin(), pids.end(), pid) != pids.end(); };
  if (spec.kind == StreamSpec::Kind::AppWindow) {
    for (const auto& process : processes)
      if (process.exe == spec.target)
        pids.push_back(process.pid);
    // Browsers and games play from helper processes.
    for (bool more = true; more;) {
      more = false;
      for (const auto& process : processes)
        if (!heard(process.pid) && heard(process.parentPid)) {
          pids.push_back(process.pid);
          more = true;
        }
    }
    return streamsOf(pids, processes);
  }
  if (spec.kind != StreamSpec::Kind::ProcessTree && spec.kind != StreamSpec::Kind::ExceptProcessTree)
    return {};
  // The isolation planner counts on Windows' rule: a process and its direct
  // children, no more. Deeper ones get a capture of their own.
  const auto root = std::find_if(processes.begin(), processes.end(), [&](const AudioProcess& process) {
    return process.pid == spec.process.pid && process.createTime == spec.process.createTime;
  });
  if (root != processes.end()) {
    pids.push_back(root->pid);
    for (const auto& process : processes)
      if (process.parentPid == root->pid)
        pids.push_back(process.pid);
  }
  auto streams = streamsOf(pids, processes);
  if (spec.kind == StreamSpec::Kind::ProcessTree)
    return streams;
  std::vector<uint32_t> others;
  for (const auto& [id, node] : nodes_)
    if (playsAudio(node) && std::find(streams.begin(), streams.end(), id) == streams.end())
      others.push_back(id);
  return others;
}

std::vector<Link> Graph::linksTo(uint32_t capture, const std::vector<uint32_t>& streams) const
{
  uint32_t left = 0, right = 0;
  for (const auto& [id, port] : ports_) {
    if (port.node != capture || port.output)
      continue;
    if (port.channel == "FL")
      left = id;
    else if (port.channel == "FR")
      right = id;
  }
  std::vector<Link> out;
  if (!left || !right)
    return out;
  for (const uint32_t stream : streams) {
    std::vector<std::pair<uint32_t, const Port*>> outputs;
    for (const auto& [id, port] : ports_)
      if (port.node == stream && port.output && !port.monitor)
        outputs.emplace_back(id, &port);
    for (size_t i = 0; i < outputs.size(); i++) {
      const Side side = sideOf(outputs[i].second->channel, i, outputs.size());
      if (side != Side::Right)
        out.push_back({outputs[i].first, left, stream, capture});
      if (side != Side::Left)
        out.push_back({outputs[i].first, right, stream, capture});
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

double captureStart(int64_t cycleNs, int64_t delayNs, uint32_t frames, bool microphone)
{
  const double period = static_cast<double>(frames);
  // A sound card hands over what it recorded during the last cycle at the
  // earliest; a delay beyond 200 ms is a driver talking nonsense.
  const double age = microphone ? std::clamp(mediaSamplesFromNs(static_cast<double>(delayNs)), period,
                                             std::max(period, 9600.0))
                                : period;
  return mediaSamplesFromNs(static_cast<double>(cycleNs)) - age;
}

} // namespace shard::audio::pipewire
