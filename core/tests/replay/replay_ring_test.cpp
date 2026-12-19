// ReplayRing end to end: packets from a fake session go in, saved files are
// decoded and compared frame by frame with what had been encoded.
//
// The material is placed on the media clock so that its content ends close to
// "now", as in a live session; a save then asks for the moment of the call.
#include "media_fixture.h"

#include "codec_fixture.h"
#include "media/clock.h"
#include "priority_task.h"
#include "record/media_file.h"
#include "replay/clip.h"
#include "replay/packet_store.h"
#include "replay/replay_ring.h"
#include "replay_timing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <thread>

using namespace shard;
using namespace shard::fixture;
using namespace std::chrono_literals;

namespace {
std::atomic<bool> denyFolder{false};
}

// Stands in for the real check, which only says no in an elevated process.
bool shard::interactiveUserCanWrite(const char*)
{
  return !denyFolder.load();
}

namespace {

constexpr int kFps = 60;

int64_t tickUs(int64_t tick)
{
  return replayRescale(tick, kFps, 1000000);
}

struct Rig {
  explicit Rig(const std::string& name, const MediaFormat& format) : dir(name), source(format), config(makeConfig(dir))
  {
    ring = std::make_unique<ReplayRing>(source, config, log.events());
    ring->setLagSource(&lag);
  }
  static Config makeConfig(const TempDir& dir)
  {
    Config config;
    config.clipsDir = dir.path() + "/clips";
    config.replay.maxSeconds = 30;
    config.replay.maxMb = 512;
    config.game.graceSeconds = 0;
    return config;
  }

  TempDir dir;
  FakeSource source;
  Config config;
  EventLog log;
  FakeLag lag;
  std::unique_ptr<ReplayRing> ring;
};

// Content ticks follow from the bounds the ring reported to the lag source.
struct Bounds {
  int start = 0;
  int end = 0;
};

Bounds bounds(const FakeLag& lag, int64_t baseTick)
{
  std::lock_guard<std::mutex> lock(lag.mutex);
  return {static_cast<int>(replayRescale(lag.startUs, 1000000, kFps) - baseTick),
          static_cast<int>(replayRescale(lag.endUs, 1000000, kFps) - baseTick)};
}

// Every presented frame shows the right content at the right time.
// `reorder` frames may be missing at the end: they belong to an unfinished
// group of B-frames and the last complete picture is held instead.
void expectExact(const DecodedFile& file, const std::set<int>& dropped, Bounds clip, int reorder)
{
  CHECK(file.decodeErrors == 0);
  CHECK(!file.video.empty());
  if (file.video.empty())
    return;
  int wrong = 0;
  for (size_t i = 0; i < file.video.size(); ++i) {
    const auto& frame = file.video[i];
    const double shown = (frame.tick - clip.start) / static_cast<double>(kFps);
    // The frame held over a gap at the start is presented from zero.
    wrong += std::fabs(frame.time - std::max(0.0, shown)) > 0.0005;
    if (i) {
      int expected = file.video[i - 1].tick + 1;
      while (dropped.count(expected))
        ++expected;
      wrong += frame.tick != expected;
    }
  }
  CHECK(wrong == 0);
  int first = clip.start;
  while (dropped.count(first))
    --first;
  CHECK(file.video.front().tick == first);
  int last = clip.end - 1;
  while (dropped.count(last))
    --last;
  CHECK(file.video.back().tick <= last && file.video.back().tick >= last - reorder);
  CHECK(std::fabs(file.videoSeconds - (clip.end - clip.start) / static_cast<double>(kFps)) < 0.002);
  for (size_t t = 0; t < file.audio.size(); ++t) {
    CHECK(file.audio[t].title == trackTitle(static_cast<int>(t)));
    CHECK(std::fabs(file.audioSeconds[t] - file.videoSeconds) < 0.022); // one AAC frame
    for (const double beep : file.audio[t].beeps) {
      const double content = beep + clip.start / static_cast<double>(kFps);
      CHECK(std::fabs(content - std::round(content)) < 0.004);
    }
  }
}

// Delivers everything, then saves `seconds` ending now.
void saveAndCheck(const EncodeSpec& spec, int seconds, int64_t endShiftTicks = 0)
{
  const Material material = encode(spec);
  Rig rig("replay-ring", material.format);
  CHECK(rig.ring->start());
  const auto frames = static_cast<int64_t>(spec.seconds * kFps);
  // The newest 20 ticks lie in the future of the save below.
  const int64_t base = replayRescale(mediaNowUs(), 1000000, kFps) - frames + 20 + endShiftTicks;
  rig.source.deliver(material.at(base).arrival(50000));
  const int64_t before = mediaNowUs();
  CHECK(rig.ring->save(seconds) == 1);
  const int64_t after = mediaNowUs();
  const auto saved = rig.log.wait("clip.saved");
  CHECK(!saved.is_null());
  if (saved.is_null())
    return;
  const Bounds clip = bounds(rig.lag, base);
  CHECK(tickUs(base + clip.end) >= before - 9000 && tickUs(base + clip.end) <= after + 9000);
  if (seconds) {
    CHECK(clip.end - clip.start == seconds * kFps);
    CHECK(saved["actualSec"] == static_cast<double>(seconds));
  } else {
    CHECK(clip.start == 0);
  }
  CHECK(saved["requestedSec"] == seconds && saved["request"] == 1);
  CHECK(!saved.contains("lag"));
  expectExact(decodeFile(saved["path"]), spec.dropped, clip, spec.bframes ? 3 : 0);
  CHECK(rig.ring->active());
  CHECK(!rig.ring->muxing());
  rig.ring->stop();
  CHECK(!rig.ring->active());
  CHECK(rig.source.sinks() == 0);
}

void exactClips()
{
  for (const std::string codec : {"h264", "hevc", "av1"})
    for (const int bframes : codec == "av1" ? std::vector<int>{0} : std::vector<int>{0, 2}) {
      section("exact clip " + codec + " bframes=" + std::to_string(bframes));
      EncodeSpec spec;
      spec.codec = codec;
      spec.seconds = 9;
      spec.bframes = bframes;
      saveAndCheck(spec, 5);
    }
  section("everything buffered, and more than is buffered");
  EncodeSpec spec;
  spec.seconds = 5;
  saveAndCheck(spec, 0);
  {
    const Material material = encode(spec);
    Rig rig("replay-ring", material.format);
    CHECK(rig.ring->start());
    const int64_t base = replayRescale(mediaNowUs(), 1000000, kFps) - 280;
    rig.source.deliver(material.at(base).arrival(0));
    rig.ring->save(60);
    const auto saved = rig.log.wait("clip.saved");
    CHECK(saved.value("requestedSec", 0) == 60);
    CHECK(saved.value("actualSec", 0.0) > 4.5 && saved.value("actualSec", 0.0) < 5.1);
    CHECK(bounds(rig.lag, base).start == 0);
  }
}

void droppedFrames()
{
  section("dropped frames at the clip's start, middle and end");
  // The save lands near tick 520 of 540, so a 5 s clip starts near tick 220.
  // Encoding and scheduling decide the exact tick; wide gaps cover both ends.
  for (const int bframes : {0, 2}) {
    EncodeSpec spec;
    spec.seconds = 9;
    spec.bframes = bframes;
    for (const auto& [from, to] : std::vector<std::pair<int, int>>{{205, 240}, {300, 330}, {400, 401}, {505, 530}})
      for (int tick = from; tick < to; ++tick)
        spec.dropped.insert(tick);
    saveAndCheck(spec, 5);
  }
}

// Plays material whose frames leave the encoder `latencyUs` after capture.
class LivePlayer {
public:
  LivePlayer(FakeSource& source, std::vector<EncodedPacket> packets, int64_t latencyUs)
      : thread_([this, &source, packets = std::move(packets), latencyUs] {
          for (const auto& packet : packets) {
            const int64_t late = packet.kind == EncodedPacket::Kind::Video ? latencyUs : 25000;
            const int64_t due = packet.dtsUs + late;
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
  section("a clip ends at the key press although the encoder is 650 ms behind");
  EncodeSpec spec;
  spec.seconds = 10;
  const Material material = encode(spec);
  Rig rig("replay-ring", material.format);
  CHECK(rig.ring->start());
  // Content runs from six seconds ago to four seconds ahead.
  const int64_t base = replayRescale(mediaNowUs(), 1000000, kFps) - 360;
  LivePlayer player(rig.source, material.at(base).arrival(650000), 650000);
  std::this_thread::sleep_for(300ms);
  const int64_t pressed = mediaNowUs();
  CHECK(rig.ring->save(4) == 1);
  const int64_t returned = mediaNowUs();
  CHECK(returned - pressed < 100000); // the caller does not wait
  const auto saved = rig.log.wait("clip.saved");
  CHECK(!saved.is_null());
  if (saved.is_null())
    return;
  CHECK(mediaNowUs() - pressed >= 600000); // the moment was not encoded before
  const Bounds clip = bounds(rig.lag, base);
  CHECK(tickUs(base + clip.end) >= pressed - 9000 && tickUs(base + clip.end) <= returned + 9000);
  CHECK(clip.end - clip.start == 240);
  expectExact(decodeFile(saved["path"]), {}, clip, 0);
  const auto waits = rig.source.waits();
  CHECK(waits.size() == 1);
  if (!waits.empty()) {
    CHECK(waits[0].mediaUs >= pressed && waits[0].mediaUs <= returned);
    CHECK(waits[0].timeoutMs == 1500);
    CHECK(waits[0].thread != std::this_thread::get_id());
  }
}

void starvedEncoder()
{
  section("a starved encoder gets longer than the delivery wait");
  EncodeSpec spec;
  spec.seconds = 8;
  const Material material = encode(spec);
  Rig rig("replay-ring", material.format);
  CHECK(rig.ring->start());
  const int64_t base = replayRescale(mediaNowUs(), 1000000, kFps) - 420;
  LivePlayer player(rig.source, material.at(base).arrival(2500000), 2500000);
  std::this_thread::sleep_for(100ms);
  const int64_t pressed = mediaNowUs();
  rig.ring->save(3);
  const auto saved = rig.log.wait("clip.saved");
  CHECK(mediaNowUs() - pressed >= 2400000);
  const Bounds clip = bounds(rig.lag, base);
  CHECK(std::abs(tickUs(base + clip.end) - pressed) < 30000);
  CHECK(saved.value("actualSec", 0.0) == 3.0);

  section("a stalled encoder ends the wait after two seconds, at its newest frame");
  Rig stalled("replay-ring", material.format);
  CHECK(stalled.ring->start());
  const int64_t early = replayRescale(mediaNowUs(), 1000000, kFps) - 480 - 180; // ended 3 s ago
  stalled.source.deliver(material.at(early).arrival(0));
  const int64_t asked = mediaNowUs();
  stalled.ring->save(3);
  const auto result = stalled.log.wait("clip.saved");
  const int64_t waited = mediaNowUs() - asked;
  CHECK(waited >= 1900000 && waited < 3500000);
  CHECK(result.value("actualSec", 0.0) == 3.0);
  const Bounds end = bounds(stalled.lag, early);
  CHECK(end.end == 479); // never after the newest video
  expectExact(decodeFile(result["path"]), {}, end, 0);
}

size_t terminals(const EventLog& log)
{
  size_t count = 0;
  for (const auto& entry : log.entries())
    count += entry.type == "clip.saved" || entry.type == "clip.dropped" ||
             (entry.type == "error" && entry.params.contains("request"));
  return count;
}

void concurrency()
{
  section("concurrent saves, stops and restarts: one result per request");
  EncodeSpec spec;
  spec.seconds = 6;
  spec.tracks = 1;
  const Material material = encode(spec);
  Rig rig("replay-ring", material.format);
  CHECK(rig.ring->start());
  const int64_t base = replayRescale(mediaNowUs(), 1000000, kFps) - 300;
  const auto packets = material.at(base).arrival(0);
  rig.source.deliver(packets);

  std::atomic<bool> done{false};
  std::mutex idsMutex;
  std::vector<uint64_t> ids;
  std::vector<std::thread> threads;
  for (int t = 0; t < 3; ++t)
    threads.emplace_back([&] {
      for (int i = 0; i < 12; ++i) {
        if (const uint64_t id = rig.ring->save(1 + i % 3)) {
          std::lock_guard<std::mutex> lock(idsMutex);
          ids.push_back(id);
        }
        std::this_thread::sleep_for(15ms);
      }
    });
  threads.emplace_back([&] { // the encoder keeps going through all of it
    while (!done.load()) {
      rig.source.deliver(packets);
      std::this_thread::sleep_for(5ms);
    }
  });
  threads.emplace_back([&] {
    for (int i = 0; i < 4; ++i) {
      std::this_thread::sleep_for(30ms);
      rig.ring->restart();
    }
  });
  threads.emplace_back([&] {
    while (!done.load()) {
      int seconds = 0;
      double mb = 0;
      rig.ring->getStats(seconds, mb);
      rig.ring->updateCaps();
      rig.ring->setCaptureActive(true);
      std::this_thread::sleep_for(3ms);
    }
  });
  for (int t = 0; t < 3; ++t)
    threads[static_cast<size_t>(t)].join();
  threads[4].join();
  rig.ring->stop();
  done.store(true);
  threads[3].join();
  threads[5].join();
  rig.ring->stop(); // the watchdog thread may have started it again

  CHECK(!ids.empty());
  CHECK(terminals(rig.log) == ids.size());
  std::map<uint64_t, int> queued;
  std::map<uint64_t, int> ended;
  bool ordered = true;
  for (const auto& entry : rig.log.entries()) {
    if (!entry.params.contains("request"))
      continue;
    const auto id = entry.params["request"].get<uint64_t>();
    if (entry.type == "clip.queued")
      ++queued[id];
    else
      ordered = ordered && queued[id] == 1 && ++ended[id] == 1;
  }
  CHECK(ordered);
  for (const uint64_t id : ids)
    CHECK(queued[id] == 1 && ended[id] == 1);
  CHECK(rig.ring->save(5) == 0); // rejected when stopped, and silent
  CHECK(rig.log.count("clip.queued") == ids.size());
}

void stopFinishesSaves()
{
  section("stop() finishes an accepted save that still waits for frames");
  EncodeSpec spec;
  spec.seconds = 8;
  const Material material = encode(spec);
  Rig rig("replay-ring", material.format);
  CHECK(rig.ring->start());
  const int64_t base = replayRescale(mediaNowUs(), 1000000, kFps) - 360;
  LivePlayer player(rig.source, material.at(base).arrival(400000), 400000);
  std::this_thread::sleep_for(100ms);
  const int64_t pressed = mediaNowUs();
  rig.ring->save(2);
  rig.ring->stop();
  CHECK(rig.log.count("clip.saved") == 1);
  CHECK(std::abs(tickUs(base + bounds(rig.lag, base).end) - pressed) < 30000);
}

// A synthetic stream: timing and sizes matter here, not pictures.
std::vector<EncodedPacket> synthetic(int seconds, int gopSeconds, size_t frameBytes)
{
  std::vector<EncodedPacket> out;
  const std::vector<uint8_t> payload(frameBytes, 0x42);
  for (int tick = 0; tick < seconds * kFps; ++tick) {
    EncodedPacket packet;
    packet.keyframe = tick % (gopSeconds * kFps) == 0;
    packet.pts = packet.dts = tick;
    packet.timebaseDen = kFps;
    packet.duration = 1;
    packet.dtsUs = tickUs(tick);
    packet.buffer = PacketBuffer::copyOf(payload.data(), payload.size());
    out.push_back(packet);
  }
  return out;
}

MediaFormat videoOnly()
{
  MediaFormat format;
  format.video.codec = "h264";
  format.video.width = kWidth;
  format.video.height = kHeight;
  format.video.fps = kFps;
  return format;
}

void caps()
{
  section("time cap keeps the history and at most one more GOP plus preroll");
  Rig rig("replay-ring", videoOnly());
  rig.config.replay.maxSeconds = 10;
  CHECK(rig.ring->start());
  int seconds = -1;
  double mb = -1;
  rig.ring->getStats(seconds, mb);
  CHECK(seconds == 0 && mb == 0);
  const auto packets = synthetic(40, 2, 1000);
  for (size_t i = 0; i < packets.size(); ++i) {
    rig.source.deliver(packets[i]);
    rig.ring->getStats(seconds, mb);
    if (i >= 12 * kFps) {
      CHECK(seconds == 10);
      const double held = mb * 1024 * 1024 / (1000 + PacketStore::kPacketOverhead) / kFps;
      CHECK(held >= 10 && held <= 14.1);
    }
  }

  section("byte cap, and lowering it live");
  rig.config.replay.maxMb = 1; // 1 MiB holds 834 packets with their overhead
  rig.ring->updateCaps();
  rig.ring->getStats(seconds, mb);
  CHECK(mb <= 1.0 && seconds >= 10);
  rig.config.replay.maxSeconds = 3;
  rig.ring->updateCaps();
  rig.ring->getStats(seconds, mb);
  CHECK(seconds == 3 && mb < 0.5);

  section("two keyframes always stay, whatever the caps");
  Rig tiny("replay-ring", videoOnly());
  tiny.config.replay.maxSeconds = 1;
  tiny.config.replay.maxMb = 1;
  CHECK(tiny.ring->start());
  for (const auto& packet : synthetic(30, 5, 10000))
    tiny.source.deliver(packet);
  tiny.ring->getStats(seconds, mb);
  CHECK(mb * 1024 * 1024 >= 5 * kFps * 10000.0);
}

void av1Flags()
{
  section("AV1 keyframes come from the bitstream, not from the encoder's flag");
  EncodeSpec spec;
  spec.codec = "av1";
  spec.seconds = 9;
  Material material = encode(spec);
  for (auto& packet : material.video)
    packet.keyframe = true; // some encoders flag every forward key or switch frame
  Rig rig("replay-ring", material.format);
  CHECK(rig.ring->start());
  const int64_t base = replayRescale(mediaNowUs(), 1000000, kFps) - 520;
  rig.source.deliver(material.at(base).arrival(0));
  rig.ring->save(5);
  const auto saved = rig.log.wait("clip.saved");
  CHECK(!saved.is_null());
  if (!saved.is_null())
    expectExact(decodeFile(saved["path"]), {}, bounds(rig.lag, base), 0);
}

void activity()
{
  section("capture activity drives start and the delayed stop");
  Rig rig("replay-ring", videoOnly());
  rig.ring->setStopDelay(1);
  rig.ring->setCaptureActive(false);
  CHECK(!rig.ring->active());
  rig.ring->setCaptureActive(true);
  CHECK(rig.ring->active());
  for (const auto& packet : synthetic(3, 2, 100))
    rig.source.deliver(packet);
  rig.ring->setCaptureActive(false);
  CHECK(rig.ring->active());
  std::this_thread::sleep_for(600ms);
  rig.ring->setCaptureActive(false);
  CHECK(rig.ring->active());
  std::this_thread::sleep_for(600ms);
  rig.ring->setCaptureActive(false);
  CHECK(!rig.ring->active());
  CHECK(rig.source.sinks() == 0);
  int seconds = 1;
  double mb = 1;
  rig.ring->getStats(seconds, mb);
  CHECK(seconds == 0 && mb == 0);
  rig.ring->setCaptureActive(true);
  CHECK(rig.ring->active());
}

void sessionFailure()
{
  section("a dead session keeps its history saveable and is replaced");
  EncodeSpec spec;
  spec.seconds = 6;
  const Material material = encode(spec);
  Rig rig("replay-ring", material.format);
  CHECK(rig.ring->start());
  const int64_t base = replayRescale(mediaNowUs(), 1000000, kFps) - 420; // ended a second ago
  rig.source.deliver(material.at(base).arrival(0));
  rig.source.fail("device removed");
  CHECK(rig.log.count("error") == 1);
  CHECK(rig.log.wait("error")["code"] == "ENCODER_FAIL");
  CHECK(!rig.log.wait("error").contains("request"));
  const int64_t asked = mediaNowUs();
  rig.ring->save(3);
  const auto saved = rig.log.wait("clip.saved");
  CHECK(!saved.is_null());
  CHECK(mediaNowUs() - asked < 1000000); // nothing more will arrive
  if (!saved.is_null())
    expectExact(decodeFile(saved["path"]), {}, bounds(rig.lag, base), 0);

  rig.ring->setCaptureActive(true);
  CHECK(rig.source.attaches == 1); // not at once
  std::this_thread::sleep_for(2200ms);
  rig.source.refuse = true;
  rig.ring->setCaptureActive(true);
  CHECK(rig.source.attaches == 2 && !rig.ring->active());
  rig.ring->setCaptureActive(true);
  CHECK(rig.source.attaches == 2);    // backs off
  CHECK(rig.log.count("error") == 1); // one incident, one message
  rig.source.refuse = false;
  std::this_thread::sleep_for(4200ms);
  rig.ring->setCaptureActive(true);
  CHECK(rig.source.attaches == 3 && rig.ring->active());

  section("an explicit start reports each failure");
  Rig refused("replay-ring", material.format);
  refused.source.refuse = true;
  CHECK(!refused.ring->start());
  CHECK(!refused.ring->start());
  CHECK(refused.log.count("error") == 2);
  CHECK(refused.ring->save(5) == 0);
}

// Behaves like a disk with `limit` bytes left.
class FullDisk final : public MediaFile {
public:
  FullDisk(std::unique_ptr<MediaFile> file, size_t limit) : file_(std::move(file)), left_(limit) {}
  bool write(const uint8_t* data, size_t size) override
  {
    if (size > left_)
      return false;
    left_ -= size;
    return file_->write(data, size);
  }
  bool seek(uint64_t position) override { return file_->seek(position); }
  bool close() override { return file_->close(); }

private:
  std::unique_ptr<MediaFile> file_;
  size_t left_;
};

void storage()
{
  EncodeSpec spec;
  spec.seconds = 5;
  const Material material = encode(spec);
  Rig rig("replay-ring", material.format);
  CHECK(rig.ring->start());
  const int64_t base = replayRescale(mediaNowUs(), 1000000, kFps) - 300;
  rig.source.deliver(material.at(base).arrival(0));
  rig.source.fail("stopped"); // saves from here on do not wait for frames
  const std::string good = rig.config.clipsDir;

  section("full disk: reported, and no partial file stays behind");
  setMediaFileFactory([](const std::string& path, std::string& error) -> std::unique_ptr<MediaFile> {
    setMediaFileFactory({});
    auto file = createMediaFile(path, error);
    return file ? std::make_unique<FullDisk>(std::move(file), 100000) : nullptr;
  });
  const uint64_t full = rig.ring->save(3);
  auto error = rig.log.wait("error", 1);
  CHECK(error.value("request", uint64_t{0}) == full && error.value("code", "") == "ENCODER_FAIL");
  CHECK(error.value("message", "").find("Save failed: could not write to the disk") == 0);
  CHECK(rig.dir.files() == 0);

  section("a folder the user's own account cannot write to");
  denyFolder = true;
  const uint64_t denied = rig.ring->save(3);
  error = rig.log.wait("error", 2);
  denyFolder = false;
  CHECK(error.value("request", uint64_t{0}) == denied && error.value("code", "") == "STORAGE_DENIED");

  section("a file where the folder should be");
  {
    std::string reason;
    const auto file = createMediaFile(rig.dir.path() + "/blocked", reason);
    CHECK(file && file->close());
  }
  rig.config.clipsDir = rig.dir.path() + "/blocked";
  const uint64_t blocked = rig.ring->save(3);
  error = rig.log.wait("error", 3);
  CHECK(error.value("request", uint64_t{0}) == blocked);
  CHECK(rig.dir.files() == 1);

  section("the folder is taken at the request, non-ASCII names work, names are unique");
  rig.config.clipsDir = good + "/Spiel \xc3\xbc\xe6\x97\xa5";
  rig.ring->save(1);
  rig.ring->save(1);
  rig.config.clipsDir = "Z:/never used";
  const auto first = rig.log.wait("clip.saved", 0);
  const auto second = rig.log.wait("clip.saved", 1);
  CHECK(!first.is_null() && !second.is_null());
  if (first.is_null() || second.is_null())
    return;
  CHECK(first["path"] != second["path"]);
  const std::string path = first["path"];
  CHECK(path.find("Spiel \xc3\xbc\xe6\x97\xa5") != std::string::npos);
  const std::string name = pathToUtf8(pathFromUtf8(path).filename());
  // clip-YYYYMMDD-HHMMSS-<microseconds>.mp4
  CHECK(name.rfind("clip-", 0) == 0 && name[13] == '-' && name[20] == '-' && name.substr(name.size() - 4) == ".mp4");
  CHECK(decodeFile(path).video.size() == 60);

  section("lag markers are attached when there is history");
  rig.config.clipsDir = good;
  {
    std::lock_guard<std::mutex> lock(rig.lag.mutex);
    rig.lag.answer = {{"frames", 60}, {"lagged", 2}, {"skipped", 1}};
  }
  rig.ring->save(1);
  CHECK(rig.log.wait("clip.saved", 2)["lag"]["lagged"] == 2);
}

void emptyRing()
{
  section("a ring without video reports the save as failed");
  Rig rig("replay-ring", videoOnly());
  CHECK(rig.ring->start());
  const uint64_t id = rig.ring->save(5);
  const auto error = rig.log.wait("error");
  CHECK(error.value("request", uint64_t{0}) == id && error.value("code", "") == "ENCODER_FAIL");
  CHECK(terminals(rig.log) == 1);
}

} // namespace

int main(int argc, char** argv)
{
  const std::vector<std::pair<std::string, std::function<void()>>> tests = {
      {"exact", exactClips},       {"dropped", droppedFrames},    {"late", lateDelivery},
      {"starved", starvedEncoder}, {"concurrency", concurrency},  {"stop", stopFinishesSaves},
      {"caps", caps},              {"av1", av1Flags},             {"activity", activity},
      {"failure", sessionFailure}, {"storage", storage},          {"empty", emptyRing}};
  for (const auto& [name, run] : tests)
    if (argc < 2 || name == argv[1])
      run();
  return finish();
}
