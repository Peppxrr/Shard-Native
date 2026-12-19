// The engine with a fake capture backend: routing, live changes, stream
// lifetime, isolation with its fallback, sinks and timing. Every fake stream
// plays a constant level, so a mix shows which streams it contains.
#include "audio_test.h"

#include "audio/engine_impl.h"
#include "media/clock.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

using namespace shard;
using namespace shard::audio;
using namespace std::chrono_literals;

namespace {

// What the test sees and controls of the fake system.
struct World {
  std::mutex mutex;
  std::map<std::string, float> levels; // by target, or "pid:<n>"
  std::vector<std::string> opened;
  std::vector<std::string> alive;
  std::vector<std::string> broken; // streams that never start
  std::vector<AudioProcess> processes;
  std::map<std::string, EndpointSessions> sessions;
  std::function<void()> onNewSession;
  bool scanFails = false;
  bool loopback = true;
  bool appWindows = true;
  bool devices = true;
  int startDelayMs = 20;
  int openDelayMs = 0;

  static std::string key(const StreamSpec& spec)
  {
    if (spec.kind == StreamSpec::Kind::ProcessTree)
      return "pid:" + std::to_string(spec.process.pid);
    return (spec.kind == StreamSpec::Kind::Input ? "in:" : spec.kind == StreamSpec::Kind::Output ? "out:" : "app:") +
           spec.target;
  }
  size_t openCount(const std::string& name)
  {
    std::lock_guard<std::mutex> lock(mutex);
    return static_cast<size_t>(std::count(opened.begin(), opened.end(), name));
  }
  std::vector<std::string> running()
  {
    std::lock_guard<std::mutex> lock(mutex);
    auto out = alive;
    std::sort(out.begin(), out.end());
    return out;
  }
};

class FakeStream final : public CaptureStream {
public:
  FakeStream(World& world, std::string key, StreamFeed& feed) : world_(world), key_(std::move(key)), feed_(feed)
  {
    std::lock_guard<std::mutex> lock(world_.mutex);
    world_.opened.push_back(key_);
    world_.alive.push_back(key_);
    level_ = world_.levels.count(key_) ? world_.levels[key_] : 0;
    broken_ = std::count(world_.broken.begin(), world_.broken.end(), key_) > 0;
    thread_ = std::thread([this, delay = world_.startDelayMs] { run(delay); });
  }
  ~FakeStream() override
  {
    stop_ = true;
    thread_.join();
    std::lock_guard<std::mutex> lock(world_.mutex);
    world_.alive.erase(std::find(world_.alive.begin(), world_.alive.end(), key_));
  }
  StreamState state() const override { return broken_ ? StreamState::Failed : since_ ? StreamState::Capturing : StreamState::Starting; }
  uint32_t failures() const override { return broken_ ? 3 : 0; }
  long lastError() const override { return broken_ ? static_cast<long>(0x88890008) : 0; }
  int64_t capturingSinceUs() const override { return since_; }

private:
  void run(int delayMs)
  {
    // The priority of a real capture thread. Without it a busy machine holds
    // this one up while the mixer goes on, which sounds like a lost device.
    const ThreadRole role(ThreadRole::Role::Capture, "test: audio capture");
    std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
    if (broken_)
      return;
    since_ = mediaNowUs();
    double at = mediaSamplesFromUs(static_cast<double>(mediaNowUs()));
    const std::vector<float> samples(480 * 2, level_);
    CapturePacket packet;
    packet.samples = samples.data();
    packet.frames = 480;
    packet.discontinuity = true;
    while (!stop_) {
      const double now = mediaSamplesFromUs(static_cast<double>(mediaNowUs()));
      while (at + 480 <= now) {
        packet.capturedAt = at;
        packet.arrivedAt = now;
        feed_.push(packet);
        packet.discontinuity = false;
        at += 480;
      }
      std::this_thread::sleep_for(3ms);
    }
  }

  World& world_;
  const std::string key_;
  StreamFeed& feed_;
  float level_ = 0;
  bool broken_ = false;
  std::atomic<bool> stop_{false};
  std::atomic<int64_t> since_{0};
  std::thread thread_;
};

class FakeScanner final : public SessionScanner {
public:
  FakeScanner(World& world, std::string device) : world_(world), device_(std::move(device)) {}
  SessionScan scan() override
  {
    std::lock_guard<std::mutex> lock(world_.mutex);
    SessionScan result;
    if (world_.scanFails) {
      result.reason = "stage=test hr=0x80004005";
      return result;
    }
    const auto it = world_.sessions.find(device_);
    if (it == world_.sessions.end()) {
      result.status = SessionScan::Status::EndpointGone;
      result.reason = "test";
      return result;
    }
    result.status = SessionScan::Status::Available;
    result.endpointId = result.endpointName = device_;
    result.sessions = it->second;
    return result;
  }

private:
  World& world_;
  const std::string device_;
};

class FakeBackend final : public CaptureBackend {
public:
  explicit FakeBackend(World& world) : world_(world) {}
  bool supports(StreamSpec::Kind kind) const override { return kind == StreamSpec::Kind::AppWindow ? world_.appWindows : world_.devices; }
  std::unique_ptr<CaptureStream> open(const StreamSpec& spec, const std::string&, StreamFeed& feed) override
  {
    std::this_thread::sleep_for(std::chrono::milliseconds(world_.openDelayMs));
    return std::make_unique<FakeStream>(world_, World::key(spec), feed);
  }
  bool processLoopbackSupported() const override { return world_.loopback; }
  std::unique_ptr<SessionScanner> scanSessions(const std::string& device, std::function<void()> wake) override
  {
    std::lock_guard<std::mutex> lock(world_.mutex);
    world_.onNewSession = std::move(wake);
    return std::make_unique<FakeScanner>(world_, device);
  }
  std::vector<AudioProcess> processes() override
  {
    std::lock_guard<std::mutex> lock(world_.mutex);
    return world_.processes;
  }
  std::string ownExecutable() const override { return "shardcore.exe"; }

private:
  World& world_;
};

// Records the last sample of every mix and checks the timeline.
struct Recorder {
  std::mutex mutex;
  int64_t next = 0;
  int64_t firstBlockUs = 0;
  int blocks = 0;
  int mixCount = 0;
  bool contiguous = true;
  float levels[kMaxMixes] = {};
  float lowest[kMaxMixes];
  float highest[kMaxMixes];

  Recorder() { resetRange(); }
  void resetRange()
  {
    std::lock_guard<std::mutex> lock(mutex);
    std::fill_n(lowest, kMaxMixes, 100.0f);
    std::fill_n(highest, kMaxMixes, -100.0f);
  }
  void operator()(const MixBlock& block)
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (!firstBlockUs)
      firstBlockUs = mediaNowUs();
    contiguous &= !next || block.firstSample == next;
    next = block.firstSample + kBlockFrames;
    blocks++;
    mixCount = block.mixCount;
    for (int mix = 0; mix < kMaxMixes; mix++) {
      levels[mix] = mix < block.mixCount ? block.mixes[mix][kBlockFrames * 2 - 1] : 0;
      for (int i = 0; mix < block.mixCount && i < kBlockFrames; i++) {
        lowest[mix] = std::min(lowest[mix], block.mixes[mix][i * 2]);
        highest[mix] = std::max(highest[mix], block.mixes[mix][i * 2]);
      }
    }
  }
  std::vector<float> now()
  {
    std::lock_guard<std::mutex> lock(mutex);
    return {levels, levels + mixCount};
  }
  std::pair<float, float> range(int mix)
  {
    std::lock_guard<std::mutex> lock(mutex);
    return {lowest[mix], highest[mix]};
  }
};

bool near(float a, float b)
{
  return std::abs(a - b) < 0.002f;
}

// Waits until the mixes have these levels.
bool reaches(Recorder& recorder, std::vector<float> expected, std::chrono::milliseconds limit = 2000ms)
{
  const auto deadline = std::chrono::steady_clock::now() + limit;
  std::vector<float> levels;
  do {
    levels = recorder.now();
    if (std::equal(levels.begin(), levels.end(), expected.begin(), expected.end(), near))
      return true;
    std::this_thread::sleep_for(5ms);
  } while (std::chrono::steady_clock::now() < deadline);
  std::printf("  mixes are:");
  for (const float level : levels)
    std::printf(" %.3f", level);
  std::printf("\n");
  return false;
}

template <class Condition>
bool eventually(Condition condition, std::chrono::milliseconds limit = 2000ms)
{
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (!condition()) {
    if (std::chrono::steady_clock::now() > deadline)
      return false;
    std::this_thread::sleep_for(5ms);
  }
  return true;
}

AudioSourceConfig row(const std::string& kind, const std::string& target, float gain = 1, bool isolated = false)
{
  AudioSourceConfig source;
  source.kind = kind;
  source.name = kind + " " + target;
  (kind == "process" ? source.window : source.id) = kind == "process" ? "::" + target : target;
  source.gain = gain;
  source.excludeFromDesktop = isolated;
  return source;
}

void testRoutingAndLifetime()
{
  World world;
  world.levels = {{"out:default", 0.1f}, {"in:mic", 0.2f}, {"out:b", 0.05f}};
  auto engine = createEngine(std::make_unique<FakeBackend>(world));
  std::vector<AudioSourceConfig> rows{row("output", "default"), row("input", "mic", 0.5f)};
  engine->setSources(rows);
  CHECK(engine->mixCount() == 3);
  std::this_thread::sleep_for(50ms);
  CHECK(world.running().empty()); // no microphone without a consumer

  Recorder recorder;
  const int64_t started = mediaNowUs();
  const int sink = engine->addSink(std::ref(recorder));
  CHECK_VALUE((mediaNowUs() - started) / 1000.0, mediaNowUs() - started < 50'000);
  CHECK(reaches(recorder, {0.2f, 0.1f, 0.1f}));
  CHECK_VALUE((recorder.firstBlockUs - started) / 1000.0, recorder.firstBlockUs - started < 200'000);

  // Gain: same streams, other rows untouched.
  recorder.resetRange();
  rows[1].gain = 1;
  engine->setSources(rows);
  CHECK(reaches(recorder, {0.3f, 0.1f, 0.2f}));
  CHECK_VALUE(recorder.range(1).first, near(recorder.range(1).first, 0.1f));
  CHECK_VALUE(recorder.range(1).second, near(recorder.range(1).second, 0.1f));

  // Disabled: its mix stays, its device closes, the other row never notices.
  rows[1].enabled = false;
  engine->setSources(rows);
  CHECK(engine->mixCount() == 3);
  CHECK(reaches(recorder, {0.1f, 0.1f, 0}));
  CHECK(eventually([&] { return world.running() == std::vector<std::string>{"out:default"}; }));
  rows[1].enabled = true;
  engine->setSources(rows);
  CHECK(reaches(recorder, {0.3f, 0.1f, 0.2f}));
  CHECK_VALUE(recorder.range(1).first, near(recorder.range(1).first, 0.1f));
  CHECK_VALUE(recorder.range(1).second, near(recorder.range(1).second, 0.1f));

  // Reordered: streams move to their new mixes without reopening.
  engine->setSources({rows[1], rows[0]});
  CHECK(reaches(recorder, {0.3f, 0.2f, 0.1f}));
  CHECK(world.openCount("out:default") == 1 && world.openCount("in:mic") == 2);

  // Every row disabled is silence on purpose; no rows at all is the default output.
  rows[0].enabled = rows[1].enabled = false;
  engine->setSources(rows);
  CHECK(reaches(recorder, {0, 0, 0}));
  CHECK(eventually([&] { return world.running().empty(); }));
  engine->setSources({});
  CHECK(engine->mixCount() == 1);
  CHECK(reaches(recorder, {0.1f}));

  // Rows beyond the last track share it, and the same device may appear twice.
  engine->setSources(std::vector<AudioSourceConfig>(kMaxAudioRows + 1, row("output", "b")));
  CHECK(engine->mixCount() == kMaxMixes);
  std::vector<float> all(static_cast<size_t>(kMaxMixes), 0.05f);
  all.front() = 0.05f * static_cast<float>(kMaxAudioRows + 1);
  all.back() = 0.1f;
  CHECK(reaches(recorder, all));

  CHECK(recorder.contiguous);
  engine->removeSink(sink);
  const int blocks = recorder.blocks;
  CHECK(eventually([&] { return world.running().empty(); }));
  CHECK(recorder.blocks == blocks);

  // Starts again, and shuts down while running.
  Recorder again;
  engine->addSink(std::ref(again));
  CHECK(reaches(again, all));
  engine.reset();
  CHECK(world.running().empty());
}

// Whoever starts listening names the mixes by the rows of that moment. Not one
// block may come from the rows before, also when the devices of the new ones
// take long to open.
void testNewRunHasNewRows()
{
  World world;
  world.levels = {{"out:default", 0.1f}, {"in:mic", 0.2f}, {"out:slow", 0.05f}};
  auto engine = createEngine(std::make_unique<FakeBackend>(world));
  const auto desktop = row("output", "default"), mic = row("input", "mic"), slow = row("output", "slow");
  engine->setSources({desktop, mic});
  Recorder first;
  const int before = engine->addSink(std::ref(first));
  CHECK(reaches(first, {0.3f, 0.1f, 0.2f}));
  first.resetRange();

  world.openDelayMs = 150; // holds up the thread that builds the new mixes
  engine->removeSink(before);
  engine->setSources({mic, desktop, slow});
  Recorder second;
  engine->addSink(std::ref(second));
  CHECK(reaches(second, {0.35f, 0.2f, 0.1f, 0.05f}));
  CHECK(second.blocks > 3);
  CHECK(second.range(2).second < 0.15f); // never the microphone; a stream that starts overshoots a little
  CHECK(first.range(1).second < 0.11f && first.range(1).first > 0.09f); // and no new row in the old run
}

void testSlowAndMissingDevices()
{
  World world;
  world.levels = {{"out:default", 0.1f}, {"in:mic", 0.2f}};
  world.startDelayMs = 700;
  world.broken = {"in:mic"};
  auto engine = createEngine(std::make_unique<FakeBackend>(world));
  engine->setSources({row("output", "default"), row("input", "mic")});
  Recorder recorder;
  const int64_t started = mediaNowUs();
  engine->addSink(std::ref(recorder));
  CHECK(mediaNowUs() - started < 50'000);
  CHECK(eventually([&] { return recorder.now().size() == 3; }, 250ms)); // blocks flow before any device is up
  CHECK(reaches(recorder, {0.1f, 0.1f, 0}));
  CHECK(recorder.contiguous);
}

void testUnsupportedRows()
{
  // Linux has no application capture: such a row is silent, and alone it
  // leaves the default output, as in the old core.
  World world;
  world.levels = {{"out:default", 0.1f}, {"in:mic", 0.2f}};
  world.loopback = world.appWindows = false;
  auto engine = createEngine(std::make_unique<FakeBackend>(world));
  engine->setSources({row("process", "game", 1, true), row("input", "mic")});
  Recorder recorder;
  engine->addSink(std::ref(recorder));
  CHECK(reaches(recorder, {0.2f, 0, 0.2f}));
  engine->setSources({row("process", "game", 1, true)});
  CHECK(reaches(recorder, {0.1f, 0.1f}));

  // A system without any capture still gets its blocks, silent.
  World nothing;
  nothing.loopback = nothing.appWindows = nothing.devices = false;
  auto silent = createEngine(std::make_unique<FakeBackend>(nothing));
  silent->setSources({});
  Recorder blocks;
  silent->addSink(std::ref(blocks));
  CHECK(eventually([&] { return blocks.now().size() == 1; }));
  CHECK(reaches(blocks, {0}) && nothing.opened.empty());
}

void testIsolation()
{
  World world;
  world.levels = {{"out:default", 0.5f}, {"pid:100", 0.1f}, {"pid:200", 0.2f}, {"pid:300", 0.05f}, {"pid:400", 0.7f}};
  world.processes = {{100, 1, "discord.exe", 10}, {200, 1, "game.exe", 20}, {400, 1, "shardcore.exe", 40}};
  world.sessions["default"].pids = {100, 200, 400};
  auto engine = createEngine(std::make_unique<FakeBackend>(world));
  std::vector<AudioSourceConfig> rows{row("output", "default"), row("process", "discord.exe", 1, true)};
  engine->setSources(rows);
  Recorder recorder;
  engine->addSink(std::ref(recorder));
  // Desktop is rebuilt from its sessions without the isolated app and without
  // Shard itself; the master has everything once.
  CHECK(reaches(recorder, {0.3f, 0.2f, 0.1f}));

  // A new application appears on a notification, well before the next pass.
  {
    std::lock_guard<std::mutex> lock(world.mutex);
    world.processes.push_back({300, 1, "music.exe", 30});
    world.sessions["default"].pids.push_back(300);
  }
  world.onNewSession();
  CHECK(reaches(recorder, {0.35f, 0.25f, 0.1f}, 400ms));

  // The isolated app restarts with another pid; nothing else is reopened.
  {
    std::lock_guard<std::mutex> lock(world.mutex);
    world.processes[0] = {500, 1, "discord.exe", 50};
    world.sessions["default"].pids[0] = 500;
    world.levels["pid:500"] = 0.15f;
  }
  CHECK(reaches(recorder, {0.4f, 0.25f, 0.15f}, 3000ms));
  CHECK(world.openCount("pid:200") == 1);
  CHECK(world.openCount("pid:400") == 0 && world.openCount("out:default") == 0);

  // Switching the app row off returns Desktop to the whole device without a
  // hole: the old streams play until the new one runs.
  recorder.resetRange();
  rows[1].enabled = false;
  engine->setSources(rows);
  CHECK(reaches(recorder, {0.5f, 0.5f, 0}));
  CHECK_VALUE(recorder.range(1).first, recorder.range(1).first > 0.24f);
  CHECK(eventually([&] { return world.running() == std::vector<std::string>{"out:default"}; }));
  recorder.resetRange();
  rows[1].enabled = true;
  engine->setSources(rows);
  CHECK(reaches(recorder, {0.4f, 0.25f, 0.15f}));
  CHECK_VALUE(recorder.range(1).first, recorder.range(1).first > 0.24f);

  // Session enumeration fails for good: Desktop falls back to the whole
  // device, the isolated app keeps its track, and a gain change does not retry.
  {
    std::lock_guard<std::mutex> lock(world.mutex);
    world.scanFails = true;
  }
  CHECK(reaches(recorder, {0.65f, 0.5f, 0.15f}, 6000ms));
  const size_t opened = world.openCount("pid:200");
  {
    std::lock_guard<std::mutex> lock(world.mutex);
    world.scanFails = false;
  }
  rows[1].gain = 2;
  engine->setSources(rows);
  CHECK(reaches(recorder, {0.8f, 0.5f, 0.3f}));
  std::this_thread::sleep_for(1200ms);
  CHECK(world.openCount("pid:200") == opened);
  // Switching isolation off and on does.
  rows[1].enabled = false;
  engine->setSources(rows);
  CHECK(reaches(recorder, {0.5f, 0.5f, 0}));
  rows[1].enabled = true;
  engine->setSources(rows);
  CHECK(reaches(recorder, {0.55f, 0.25f, 0.3f}));
  CHECK(recorder.contiguous);
}

void testBrokenProcessCapture()
{
  World world;
  world.levels = {{"out:default", 0.5f}, {"pid:200", 0.2f}};
  world.processes = {{100, 1, "discord.exe", 10}, {200, 1, "game.exe", 20}};
  world.sessions["default"].pids = {100, 200};
  world.broken = {"pid:200"};
  auto engine = createEngine(std::make_unique<FakeBackend>(world));
  engine->setSources({row("output", "default"), row("process", "discord.exe", 1, true)});
  Recorder recorder;
  engine->addSink(std::ref(recorder));
  CHECK(reaches(recorder, {0.5f, 0.5f, 0}, 4000ms));
}

void testSinks()
{
  World world;
  auto engine = createEngine(std::make_unique<FakeBackend>(world));
  // Sinks may come and go from within a call.
  std::atomic<int> first{0}, second{0};
  int firstId = 0;
  firstId = engine->addSink([&](const MixBlock&) {
    if (++first == 3) {
      engine->removeSink(firstId);
      engine->addSink([&](const MixBlock&) { second++; });
    }
  });
  CHECK(eventually([&] { return second > 3; }));
  CHECK(first == 3);
  engine->removeSink(12345); // unknown ids are ignored
}

} // namespace

int main()
{
  testRoutingAndLifetime();
  testNewRunHasNewRows();
  testSlowAndMissingDevices();
  testUnsupportedRows();
  testIsolation();
  testBrokenProcessCapture();
  testSinks();
  return testResult("audio engine");
}
