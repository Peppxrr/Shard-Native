// Recorder end to end: live packets in, the fragmented MP4 decoded afterwards,
// with late encoders, slow and full disks, failed sessions and a killed process.
#include "media_fixture.h"

#include "codec_fixture.h"
#include "media/clock.h"
#include "record/media_file.h"
#include "record/recorder.h"
#include "record/recorder_limits.h"
#include "replay_timing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>

using namespace shard;
using namespace shard::fixture;
using namespace std::chrono_literals;

namespace {

constexpr int kFps = 60;

struct Rig {
  explicit Rig(const MediaFormat& format) : dir("recorder"), source(format), config(makeConfig(dir.path()))
  {
    recorder = std::make_unique<Recorder>(source, config, log.events());
    recorder->setLagSource(&lag);
  }
  static Config makeConfig(const std::string& dir)
  {
    Config config;
    config.recordingsDir = dir + "/recordings";
    return config;
  }

  TempDir dir;
  FakeSource source;
  Config config;
  EventLog log;
  FakeLag lag;
  std::unique_ptr<Recorder> recorder;
};

int64_t nowTick()
{
  return replayRescale(mediaNowUs(), 1000000, kFps);
}

// Runs of consecutive content ticks, with the A/V offset of the file: the
// presentation time of the first frame's content.
struct Content {
  std::vector<std::pair<int, int>> runs; // first and last tick
  double zero = 0;                       // file time of content tick 0
  bool steady = true;                    // every frame sits at zero + tick / fps
};

Content content(const DecodedFile& file)
{
  Content out;
  for (const auto& frame : file.video) {
    if (out.runs.empty() || frame.tick != out.runs.back().second + 1)
      out.runs.emplace_back(frame.tick, frame.tick);
    out.runs.back().second = frame.tick;
    const double zero = frame.time - frame.tick / static_cast<double>(kFps);
    if (&frame == &file.video.front())
      out.zero = zero;
    out.steady = out.steady && std::fabs(zero - out.zero) < 0.0005;
  }
  return out;
}

void expectSync(const DecodedFile& file, const Content& video)
{
  for (const auto& track : file.audio) {
    CHECK(!track.beeps.empty());
    for (const double beep : track.beeps) {
      const double at = beep - video.zero;
      CHECK(std::fabs(at - std::round(at)) < 0.004);
    }
  }
}

void basic()
{
  for (const std::string codec : {"h264", "hevc", "av1"}) {
    section("record and stop, " + codec);
    EncodeSpec spec;
    spec.codec = codec;
    spec.seconds = 8;
    spec.bframes = codec == "av1" ? 0 : 2;
    const Material material = encode(spec);
    Rig rig(material.format);
    rig.lag.answer = {{"frames", 1}};
    CHECK(!rig.recorder->active() && rig.recorder->currentPath().empty());
    CHECK(rig.recorder->start());
    CHECK(rig.recorder->start()); // already recording
    CHECK(rig.recorder->active());
    const std::string path = rig.recorder->currentPath();
    const auto begun = rig.log.wait("recording.state");
    CHECK(begun["active"] == true && begun["path"] == path);
    const int64_t base = nowTick() - 480;
    rig.source.deliver(material.at(base).arrival(80000));
    rig.recorder->stopAndWait();
    CHECK(!rig.recorder->active() && rig.recorder->currentPath().empty());
    CHECK(rig.source.sinks() == 0);
    const auto ended = rig.log.wait("recording.state", 1);
    CHECK(ended["active"] == false && ended["path"] == path && ended["lag"]["frames"] == 1);
    CHECK(rig.log.entries().size() == 2);
    const std::string name = pathToUtf8(pathFromUtf8(path).filename());
    CHECK(name.rfind("recording-", 0) == 0 && name[18] == '-' && name[25] == '-');

    const auto file = decodeFile(path);
    const Content video = content(file);
    CHECK(file.decodeErrors == 0 && video.steady);
    CHECK(video.runs.size() == 1 && video.runs[0].first == 0 && video.runs[0].second >= 476);
    expectSync(file, video);
    CHECK(file.audio.size() == 2 && file.audio[1].title == trackTitle(1));
  }
}

// Plays packets at `captured + latency`, like a real session.
class LivePlayer {
public:
  LivePlayer(FakeSource& source, std::vector<EncodedPacket> packets, int64_t latencyUs)
      : thread_([this, &source, packets = std::move(packets), latencyUs] {
          for (const auto& packet : packets) {
            const int64_t due = packet.dtsUs + (packet.kind == EncodedPacket::Kind::Video ? latencyUs : 25000);
            while (!stop_.load() && mediaNowUs() < due)
              std::this_thread::sleep_for(1ms);
            if (stop_.load())
              return;
            source.deliver(packet);
          }
        })
  {
  }
  ~LivePlayer()
  {
    stop_.store(true);
    thread_.join();
  }

private:
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

void lateDelivery()
{
  for (const int bframes : {0, 2}) {
    section("stop keeps what is 650 ms deep in the encoder and nothing later, bframes=" + std::to_string(bframes));
    EncodeSpec spec;
    spec.seconds = 8;
    spec.bframes = bframes;
    const Material material = encode(spec);
    Rig rig(material.format);
    CHECK(rig.recorder->start());
    const int64_t base = nowTick() - 120; // 2 s of content exist already
    LivePlayer player(rig.source, material.at(base).arrival(650000), 650000);
    std::this_thread::sleep_for(1000ms);
    const int64_t pressed = mediaNowUs();
    rig.recorder->stop();
    const int64_t returned = mediaNowUs();
    CHECK(returned - pressed < 100000); // the caller does not wait
    const auto ended = rig.log.wait("recording.state", 1);
    const int64_t waited = mediaNowUs() - pressed;
    CHECK(waited >= 600000 && waited < 1500000);

    const auto waits = rig.source.waits();
    CHECK(waits.size() == 1);
    if (!waits.empty()) {
      CHECK(waits[0].mediaUs >= pressed && waits[0].mediaUs <= returned);
      CHECK(waits[0].timeoutMs == 1500);
      CHECK(waits[0].sinks == 1); // still attached: the wait comes before detach()
      CHECK(waits[0].thread != std::this_thread::get_id());
    }

    const auto file = decodeFile(ended["path"]);
    const Content video = content(file);
    CHECK(file.decodeErrors == 0 && video.steady && video.runs.size() == 1);
    if (video.runs.empty())
      continue;
    // Content is cut at the key press: nothing after it, and at most an
    // unfinished B-frame group is missing before it.
    const int last = static_cast<int>(replayRescale(pressed, 1000000, kFps) - base) - 1;
    CHECK(video.runs[0].second <= last + 1);
    CHECK(video.runs[0].second >= last - (bframes ? 3 : 0));
    const double stopAt = static_cast<double>(pressed) / 1e6 - static_cast<double>(base) / kFps + video.zero;
    for (const double seconds : file.audioSeconds)
      CHECK(seconds <= stopAt + 0.010 && seconds >= stopAt - 0.030);
    expectSync(file, video);
  }

  section("an encoder that never delivers ends the wait after 1.5 s");
  EncodeSpec spec;
  spec.seconds = 3;
  const Material material = encode(spec);
  Rig rig(material.format);
  CHECK(rig.recorder->start());
  rig.source.deliver(material.at(nowTick() - 300).arrival(0)); // ended 2 s ago
  const int64_t pressed = mediaNowUs();
  rig.recorder->stop();
  const auto ended = rig.log.wait("recording.state", 1);
  const int64_t waited = mediaNowUs() - pressed;
  CHECK(waited >= 1400000 && waited < 2500000);
  CHECK(decodeFile(ended["path"]).video.size() == 180);
}

// Passes writes on after `delay` per call while `slow`, and fails them when
// `limit` bytes are used up.
struct DiskBehaviour {
  std::atomic<bool> slow{false};
  std::atomic<int64_t> left{INT64_MAX};
  std::atomic<int> writes{0};
};

class TestDisk final : public MediaFile {
public:
  TestDisk(std::unique_ptr<MediaFile> file, DiskBehaviour& behaviour) : file_(std::move(file)), b_(behaviour) {}
  bool write(const uint8_t* data, size_t size) override
  {
    ++b_.writes;
    while (b_.slow.load())
      std::this_thread::sleep_for(1ms);
    const int64_t part = std::min(static_cast<int64_t>(size), b_.left.load());
    b_.left -= part;
    return file_->write(data, static_cast<size_t>(part)) && part == static_cast<int64_t>(size);
  }
  bool seek(uint64_t position) override { return file_->seek(position); }
  bool close() override { return file_->close(); }

private:
  std::unique_ptr<MediaFile> file_;
  DiskBehaviour& b_;
};

void useDisk(DiskBehaviour& behaviour)
{
  setMediaFileFactory([&behaviour](const std::string& path, std::string& error) -> std::unique_ptr<MediaFile> {
    // createMediaFile() would ask this factory again.
    setMediaFileFactory({});
    auto file = createMediaFile(path, error);
    useDisk(behaviour);
    return file ? std::make_unique<TestDisk>(std::move(file), behaviour) : nullptr;
  });
}

void slowDisk()
{
  section("a disk that hangs loses whole GOPs, never blocks the encoder, stays in sync");
  EncodeSpec spec;
  spec.seconds = 30;
  spec.bframes = 2;
  const Material material = encode(spec);
  Rig rig(material.format);
  const RecorderLimits defaults = recorderLimits();
  recorderLimits().queueBytes = 600000; // several seconds of this material
  recorderLimits().audioReserveBytes = 4000000;
  DiskBehaviour disk;
  useDisk(disk);
  CHECK(rig.recorder->start());
  const int64_t base = nowTick() - 1800;
  const auto packets = material.at(base).arrival(80000);
  const size_t third = packets.size() / 3;
  int64_t slowest = 0;
  const auto deliver = [&](size_t from, size_t to) {
    for (size_t i = from; i < to; ++i) {
      const int64_t before = mediaNowUs();
      rig.source.deliver(packets[i]);
      slowest = std::max(slowest, mediaNowUs() - before);
      if (i % 50 == 0)
        std::this_thread::sleep_for(1ms); // let a healthy disk keep up
    }
  };
  deliver(0, third);
  std::this_thread::sleep_for(300ms);
  disk.slow = true;
  deliver(third, 2 * third);
  disk.slow = false;
  std::this_thread::sleep_for(300ms);
  deliver(2 * third, packets.size());
  rig.recorder->stopAndWait();
  setMediaFileFactory({});
  recorderLimits() = defaults;

  CHECK(slowest < 50000);
  CHECK(rig.log.count("error") == 1); // once, although many GOPs were lost
  CHECK(rig.log.wait("error")["code"] == "STORAGE_SLOW");
  const auto file = decodeFile(rig.log.wait("recording.state", 1)["path"]);
  const Content video = content(file);
  CHECK(file.decodeErrors == 0);
  CHECK(video.steady); // what survived is where it belongs
  CHECK(video.runs.size() >= 2);
  if (video.runs.size() < 2)
    return;
  CHECK(video.runs.front().first == 0 && video.runs.back().second >= 1796);
  // Writing resumes on keyframes. The last frame before a gap may be a P-frame
  // whose B-frames, which follow it in decode order, were already left out.
  for (size_t i = 1; i < video.runs.size(); ++i)
    CHECK(video.runs[i].first % 120 == 0 ||
          video.runs[i].first - video.runs[i - 1].second - 1 <= spec.bframes);
  CHECK(video.runs.back().first % 120 == 0);
  for (const auto& track : file.audio)
    CHECK(track.beeps.size() == 29); // audio continued through the gap
  expectSync(file, video);
}

void fullDisk()
{
  section("a full disk ends the recording with a playable file");
  EncodeSpec spec;
  spec.seconds = 20;
  const Material material = encode(spec);
  Rig rig(material.format);
  DiskBehaviour disk;
  disk.left = 500000;
  useDisk(disk);
  CHECK(rig.recorder->start());
  const int64_t base = nowTick() - 1200;
  rig.source.deliver(material.at(base).arrival(0));
  const auto ended = rig.log.wait("recording.state", 1);
  setMediaFileFactory({});
  CHECK(ended["active"] == false);
  CHECK(!rig.recorder->active());
  CHECK(rig.source.sinks() == 0);
  const auto error = rig.log.wait("error");
  CHECK(error["code"] == "STORAGE_FAILED");
  CHECK(error.value("message", "").find("Recording stopped: could not write to the disk") == 0);
  const std::string path = ended["path"];
  CHECK(!path.empty());
  if (!path.empty()) {
    const auto file = decodeFile(path);
    CHECK(file.decodeErrors == 0 && file.video.size() >= 240);
    expectSync(file, content(file));
  }
  rig.recorder->stop(); // nothing left to stop
  CHECK(rig.log.count("recording.state") == 2);

  section("no room to begin with");
  const RecorderLimits defaults = recorderLimits();
  recorderLimits().minFreeBytes = UINT64_MAX;
  CHECK(!rig.recorder->start());
  CHECK(!rig.recorder->start()); // automatic recording retries twice a second
  recorderLimits() = defaults;
  CHECK(rig.log.count("error") == 2);
  CHECK(rig.log.wait("error", 1)["code"] == "STORAGE_FULL");
  CHECK(rig.log.count("recording.state") == 2);
}

void lifecycle()
{
  EncodeSpec spec;
  spec.seconds = 5;
  const Material material = encode(spec);

  section("nothing captured: no file, empty path");
  {
    Rig rig(material.format);
    CHECK(rig.recorder->start());
    rig.recorder->stopAndWait();
    const auto ended = rig.log.wait("recording.state", 1);
    CHECK(ended["active"] == false && ended["path"] == "" && !ended.contains("lag"));
    CHECK(rig.dir.files() == 0);
    CHECK(rig.log.count("error") == 0);
  }

  section("a failed session finalizes what was recorded");
  {
    Rig rig(material.format);
    CHECK(rig.recorder->start());
    rig.source.deliver(material.at(nowTick() - 300).arrival(0));
    rig.source.fail("device removed");
    const auto ended = rig.log.wait("recording.state", 1);
    CHECK(rig.log.wait("error")["code"] == "ENCODER_FAIL");
    const auto file = decodeFile(ended["path"]);
    CHECK(file.decodeErrors == 0 && file.video.size() == 300);
    CHECK(rig.source.sinks() == 0);
    CHECK(rig.recorder->start()); // and the next one works
    CHECK(rig.recorder->active());
  }

  section("a refused session leaves nothing behind and is reported once");
  {
    Rig rig(material.format);
    rig.source.refuse = true;
    CHECK(!rig.recorder->start());
    CHECK(!rig.recorder->start());
    CHECK(!rig.recorder->active());
    CHECK(rig.dir.files() == 0);
    CHECK(rig.log.count("error") == 1 && rig.log.count("recording.state") == 0);
  }

  section("stop and start in a row make two files, with events in order");
  {
    Rig rig(material.format);
    const auto packets = material.at(nowTick() - 120).arrival(0); // reaches 3 s ahead
    CHECK(rig.recorder->start());
    const std::string first = rig.recorder->currentPath();
    rig.source.deliver(packets);
    rig.recorder->stop();
    CHECK(rig.recorder->start());
    const std::string second = rig.recorder->currentPath();
    CHECK(first != second && !second.empty());
    rig.source.deliver(packets);
    CHECK(rig.recorder->prepareVideoReset());
    CHECK(!rig.recorder->active() && rig.source.sinks() == 0);
    const auto events = rig.log.entries();
    CHECK(events.size() == 4);
    if (events.size() == 4) {
      CHECK(events[0].params["active"] == true && events[0].params["path"] == first);
      CHECK(events[1].params["active"] == false && events[1].params["path"] == first);
      CHECK(events[2].params["active"] == true && events[2].params["path"] == second);
      CHECK(events[3].params["active"] == false && events[3].params["path"] == second);
    }
    CHECK(decodeFile(first).decodeErrors == 0 && decodeFile(second).decodeErrors == 0);
  }

  section("an interrupted recording is remembered until it goes on or is stopped");
  {
    using Interruption = Recorder::Interruption;
    Rig rig(material.format);
    const auto packets = material.at(nowTick() - 300).arrival(0);
    CHECK(rig.recorder->start() && rig.recorder->interruption() == Interruption::None);
    rig.source.deliver(packets);
    CHECK(rig.recorder->prepareVideoReset() && rig.recorder->interruption() == Interruption::Reset);
    // The device is still gone, so the pipeline is reset once more.
    CHECK(rig.recorder->prepareVideoReset() && rig.recorder->interruption() == Interruption::Reset);
    CHECK(rig.recorder->start() && rig.recorder->interruption() == Interruption::None);
    rig.source.deliver(packets);
    rig.source.fail("device removed");
    rig.log.wait("recording.state", 3);
    CHECK(rig.recorder->interruption() == Interruption::Reset);
    rig.recorder->stop(); // the user gave up
    CHECK(rig.recorder->interruption() == Interruption::None);
    CHECK(rig.recorder->start());
    rig.source.deliver(packets);
    rig.recorder->stopAndWait();
    CHECK(rig.recorder->interruption() == Interruption::None);
  }

  section("a recording ends where the PC went to sleep");
  {
    Rig rig(material.format);
    const int64_t usual = std::exchange(recorderLimits().pauseUs, 200'000);
    CHECK(rig.recorder->start());
    rig.source.deliver(material.at(nowTick() - 300).arrival(0));
    std::this_thread::sleep_for(400ms);
    rig.source.deliver(material.at(nowTick()).arrival(0)); // awake again
    const auto ended = rig.log.wait("recording.state", 1);
    const auto file = decodeFile(ended["path"]);
    CHECK(file.decodeErrors == 0 && file.video.size() == 300);
    CHECK(rig.log.count("error") == 0);
    CHECK(rig.recorder->interruption() == Recorder::Interruption::Pause);
    CHECK(rig.recorder->start() && rig.recorder->recording());
    recorderLimits().pauseUs = usual;
  }

  section("starts and stops from several threads");
  {
    Rig rig(material.format);
    const auto packets = material.at(nowTick() - 120).arrival(0);
    std::atomic<bool> done{false};
    std::thread session([&] {
      while (!done.load()) {
        rig.source.deliver(packets);
        std::this_thread::sleep_for(2ms);
      }
    });
    std::vector<std::thread> callers;
    for (int t = 0; t < 3; ++t)
      callers.emplace_back([&, t] {
        for (int i = 0; i < 8; ++i) {
          if (t == 0)
            rig.recorder->start();
          else if (t == 1)
            rig.recorder->stop();
          else
            rig.recorder->prepareVideoReset();
          std::this_thread::sleep_for(7ms);
        }
      });
    for (auto& caller : callers)
      caller.join();
    rig.recorder->stopAndWait();
    done = true;
    session.join();
    bool expected = true;
    for (const auto& entry : rig.log.entries()) {
      if (entry.type != "recording.state")
        continue;
      CHECK(entry.params["active"] == expected); // strictly alternating
      expected = !expected;
    }
    CHECK(expected);
    CHECK(rig.log.count("error") == 0);
  }
}

// Child: records for a while, then dies without any cleanup.
int killChild(const std::string& dir)
{
  EncodeSpec spec;
  spec.seconds = 9;
  spec.bframes = 2;
  const Material material = encode(spec);
  FakeSource source(material.format);
  Config config = Rig::makeConfig(dir);
  EventLog log;
  Recorder recorder(source, config, log.events());
  if (!recorder.start())
    return 2;
  source.deliver(material.at(nowTick() - 540).arrival(80000));
  std::this_thread::sleep_for(500ms); // the writer is idle, the recording open
  std::_Exit(42);
}

void killedProcess(const std::string& self)
{
  section("a core killed mid-recording leaves a playable file");
  TempDir dir("recorder-kill");
  std::string command = "\"" + self + "\" --kill-child \"" + dir.path() + "\"";
#ifdef _WIN32
  command = "\"" + command + "\""; // cmd.exe strips the outer pair
#endif
  const int status = std::system(command.c_str());
  CHECK(status != 0);
  CHECK(dir.files() == 1);
  for (const auto& entry : std::filesystem::recursive_directory_iterator(pathFromUtf8(dir.path()))) {
    if (!entry.is_regular_file())
      continue;
    const auto file = decodeFile(pathToUtf8(entry.path()));
    const Content video = content(file);
    CHECK(file.decodeErrors == 0);
    // Everything up to the last complete fragment: keyframes cut one every
    // two seconds, so of nine seconds at least eight survive.
    CHECK(file.video.size() >= 480);
    CHECK(video.steady && video.runs.size() == 1 && video.runs[0].first == 0);
    expectSync(file, video);
  }
}

} // namespace

int main(int argc, char** argv)
{
  if (argc == 3 && std::string(argv[1]) == "--kill-child")
    return killChild(argv[2]);
  const std::string self = argv[0];
  const std::vector<std::pair<std::string, std::function<void()>>> tests = {
      {"basic", basic},       {"late", lateDelivery},   {"slow", slowDisk},
      {"full", fullDisk},     {"lifecycle", lifecycle}, {"kill", [&] { killedProcess(self); }}};
  for (const auto& [name, run] : tests)
    if (argc < 2 || name == argv[1])
      run();
  return finish();
}
