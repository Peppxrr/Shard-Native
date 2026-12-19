#include "linux_logic_tests.h"
#include "test_util.h"

#include "audio/linux/audio_graph.h"

#include <cmath>

using namespace shard;
using namespace shard::audio;
using namespace shard::audio::pipewire;

namespace {

Properties props(std::map<std::string, std::string> values)
{
  return [values = std::move(values)](const char* key) -> const char* {
    const auto it = values.find(key);
    return it == values.end() ? nullptr : it->second.c_str();
  };
}

void addPort(Graph& graph, uint32_t id, uint32_t node, bool output, const char* channel, bool monitor = false)
{
  graph.add(id, "Port", props({{"node.id", std::to_string(node)}, {"port.direction", output ? "out" : "in"},
                               {"audio.channel", channel}, {"port.monitor", monitor ? "true" : "false"}}));
}

void addLink(Graph& graph, uint32_t id, uint32_t from, uint32_t to)
{
  graph.add(id, "Link", props({{"link.output.node", std::to_string(from)}, {"link.input.node", std::to_string(to)},
                               {"link.output.port", "0"}, {"link.input.port", "0"}}));
}

void addStream(Graph& graph, uint32_t id, const char* pid, const char* binary, bool running = true)
{
  const auto global = props({{"media.class", "Stream/Output/Audio"}, {"node.name", binary}, {"client.id", "900"}});
  CHECK(Graph::wantsDescription("Node", global));
  graph.add(id, "Node", global);
  graph.describe(id, props({{"application.process.id", pid}, {"application.process.binary", binary}}), running);
}

Graph desktop()
{
  Graph graph;
  graph.add(30, "Node", props({{"media.class", "Audio/Sink"}, {"node.name", "alsa_output.pci.analog"},
                               {"node.description", "Speakers"}}));
  graph.add(31, "Node", props({{"media.class", "Audio/Sink"}, {"node.name", "alsa_output.hdmi"}, {"node.nick", "HDMI"}}));
  graph.add(32, "Node", props({{"media.class", "Audio/Source"}, {"node.name", "alsa_input.usb"},
                               {"node.description", "Headset"}}));
  graph.add(33, "Node", props({{"media.class", "Midi/Bridge"}, {"node.name", "Midi-Bridge"}}));
  graph.add(900, "Client", props({{"pipewire.sec.pid", "70"}})); // the PulseAudio server
  graph.setDefault("default.audio.sink", R"({"name":"alsa_output.pci.analog"})");
  graph.setDefault("default.audio.source", R"({"name":"alsa_input.usb"})");
  return graph;
}

const std::vector<AudioProcess> kProcesses{
    {70, 1, "pipewire-pulse", 1}, {100, 1, "steam", 1},          {110, 100, "eldenring.exe", 1},
    {200, 1, "firefox", 1},       {201, 200, "firefox", 1},      {300, 1, "discord", 1},
    {301, 300, "discord", 1},     {2, 0, "kthreadd", 1},         {400, 1, "mpv", 1},
};

void testDevices()
{
  const Graph graph = desktop();
  const auto devices = graph.devices();
  CHECK_EQ(devices.size(), size_t{3});
  if (devices.size() == 3) {
    CHECK_EQ(devices[0].name, std::string("HDMI"));
    CHECK_EQ(devices[1].id, std::string("alsa_output.pci.analog"));
    CHECK(!devices[1].input && devices[2].input);
  }
  CHECK_EQ(graph.deviceName("default", false), std::string("alsa_output.pci.analog"));
  CHECK_EQ(graph.deviceName("default", true), std::string("alsa_input.usb"));
  CHECK_EQ(graph.deviceName("alsa_output.hdmi.monitor", false), std::string("alsa_output.hdmi"));
  CHECK_EQ(graph.deviceName("alsa_output.hdmi", false), std::string("alsa_output.hdmi"));

  Graph other = graph;
  CHECK(!other.setDefault("default.audio.sink", R"({"name":"alsa_output.pci.analog"})"));
  CHECK(!other.setDefault("default.configured.audio.sink", R"({"name":"x"})"));
  CHECK(other.setDefault("default.audio.sink", nullptr));
  CHECK_EQ(other.deviceName("default", false), std::string());
  CHECK(other.remove(31));
  CHECK(!other.remove(31));
  CHECK_EQ(other.devices().size(), size_t{2});
}

void testSessions()
{
  Graph graph = desktop();
  addStream(graph, 50, "110", "wine64-preloader"); // Wine names its loader
  addStream(graph, 51, "201", "firefox", false);
  addStream(graph, 52, "2", "Discord"); // Flatpak: the number inside the sandbox
  addStream(graph, 53, "400", "mpv");
  graph.add(60, "Node", props({{"media.class", "Audio/Sink"}, {"node.name", "easyeffects_sink"}}));
  graph.add(61, "Node", props({{"node.name", "ee_filter"}}));
  addLink(graph, 80, 50, 60); // through an effects chain to the speakers
  addLink(graph, 81, 60, 61);
  addLink(graph, 82, 61, 30);
  addLink(graph, 83, 51, 30);
  addLink(graph, 84, 52, 30);
  addLink(graph, 85, 53, 31);
  auto scan = graph.sessionsOn("default", kProcesses);
  CHECK(scan.status == SessionScan::Status::Available);
  CHECK_EQ(scan.endpointId, std::string("alsa_output.pci.analog"));
  CHECK_EQ(scan.endpointName, std::string("Speakers"));
  CHECK((scan.sessions.pids == std::vector<uint32_t>{110, 201, 300}));
  CHECK((scan.sessions.activePids == std::vector<uint32_t>{110, 300}));
  scan = graph.sessionsOn("alsa_output.hdmi", kProcesses);
  CHECK((scan.sessions.pids == std::vector<uint32_t>{400}));
  scan = graph.sessionsOn("alsa_output.gone", kProcesses);
  CHECK(scan.status == SessionScan::Status::EndpointGone);

  CHECK((graph.streamsOf({300, 301}, kProcesses) == std::vector<uint32_t>{52}));
  CHECK((graph.streamsOf({110, 400}, kProcesses) == std::vector<uint32_t>{50, 53}));
  CHECK(graph.streamsOf({1}, kProcesses).empty());

  // A program that speaks PipeWire itself is known by its connection.
  graph.add(901, "Client", props({{"pipewire.sec.pid", "400"}}));
  graph.add(54, "Node", props({{"media.class", "Stream/Output/Audio"}, {"client.id", "901"}}));
  CHECK((graph.streamsOf({400}, kProcesses) == std::vector<uint32_t>{53, 54}));
}

void testApplicationStreams()
{
  Graph graph = desktop();
  addStream(graph, 50, "110", "wine64-preloader"); // eldenring.exe, a child of steam
  addStream(graph, 51, "201", "firefox");
  addStream(graph, 52, "300", "discord");
  addStream(graph, 53, "400", "mpv");
  using Kind = StreamSpec::Kind;
  using Ids = std::vector<uint32_t>;
  auto processes = kProcesses;
  processes.push_back({1, 0, "systemd", 1});
  const auto streams = [&](Kind kind, const char* exe, uint32_t pid = 0, uint64_t created = 1) {
    return graph.streamsFor({kind, exe, {pid, created}}, processes);
  };
  CHECK((streams(Kind::AppWindow, "firefox") == Ids{51}));
  CHECK((streams(Kind::AppWindow, "steam") == Ids{50})); // what it started counts
  CHECK(streams(Kind::AppWindow, "vlc").empty());
  CHECK((streams(Kind::ProcessTree, "", 100) == Ids{50}));
  CHECK((streams(Kind::ProcessTree, "", 200) == Ids{51}));
  CHECK((streams(Kind::ProcessTree, "", 1) == Ids{52, 53})); // direct children only
  CHECK(streams(Kind::ProcessTree, "", 300, 2).empty()); // the number was reused
  CHECK((streams(Kind::ExceptProcessTree, "", 300) == Ids{50, 51, 53}));
  CHECK(streams(Kind::Output, "default").empty());
}

void testLinks()
{
  Graph graph = desktop();
  addStream(graph, 50, "400", "mpv");
  addStream(graph, 51, "400", "mpv");
  graph.add(90, "Node", props({{"media.class", "Stream/Input/Audio"}, {"node.name", "shard"}}));
  addPort(graph, 500, 50, true, "FL");
  addPort(graph, 501, 50, true, "FR");
  addPort(graph, 502, 50, true, "FL", true); // a monitor port is not the stream
  addPort(graph, 510, 51, true, "MONO");
  CHECK(graph.linksTo(90, {50, 51}).empty()); // Shard's own ports come later
  addPort(graph, 590, 90, false, "FL");
  addPort(graph, 591, 90, false, "FR");
  CHECK((graph.linksTo(90, {50, 51}) ==
         std::vector<Link>{{500, 590, 50, 90}, {501, 591, 50, 90}, {510, 590, 51, 90}, {510, 591, 51, 90}}));
  CHECK(graph.linksTo(90, {}).empty());

  // 5.1: the centre reaches both sides. Unnamed channels alternate.
  addStream(graph, 52, "400", "mpv");
  for (const auto& [id, channel] : {std::pair{520u, "FL"}, {521u, "FR"}, {522u, "FC"}, {523u, "LFE"}, {524u, "RL"}, {525u, "RR"}})
    addPort(graph, id, 52, true, channel);
  CHECK_EQ(graph.linksTo(90, {52}).size(), size_t{8});
  addStream(graph, 53, "400", "mpv");
  addPort(graph, 530, 53, true, "AUX0");
  addPort(graph, 531, 53, true, "AUX1");
  CHECK((graph.linksTo(90, {53}) == std::vector<Link>{{530, 590, 53, 90}, {531, 591, 53, 90}}));
}

void testCaptureTime()
{
  const auto near = [](double a, double b) { return std::abs(a - b) < 0.01; };
  constexpr int64_t cycle = 1'000'000'000; // one second: sample 48000
  CHECK(near(captureStart(cycle, 0, 1024, false), 48000 - 1024));
  CHECK(near(captureStart(cycle, 999'000'000, 1024, false), 48000 - 1024));
  CHECK(near(captureStart(cycle, 50'000'000, 1024, true), 48000 - 2400));
  CHECK(near(captureStart(cycle, 0, 1024, true), 48000 - 1024));
  CHECK(near(captureStart(cycle, 5'000'000'000, 1024, true), 48000 - 9600));
  CHECK(near(captureStart(cycle, -7, 1024, true), 48000 - 1024));
}

} // namespace

void testAudioGraph()
{
  testDevices();
  testSessions();
  testApplicationStreams();
  testLinks();
  testCaptureTime();
}
