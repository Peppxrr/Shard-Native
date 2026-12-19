// Cost of the replay ring: time per packet on the encoder thread, and process
// memory for five minutes at 16 Mbps against the payload it holds.
#include "media_fixture.h"

#include "replay/replay_ring.h"
#include "replay_timing.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#include <fstream>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace shard;
using namespace shard::fixture;

namespace {

constexpr int kFps = 60;
constexpr int kRate = 48000;

double privateMb()
{
#ifdef _WIN32
  PROCESS_MEMORY_COUNTERS_EX counters{};
  GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
  return static_cast<double>(counters.PrivateUsage) / (1024 * 1024);
#else
  std::ifstream in("/proc/self/statm");
  long total = 0;
  long resident = 0;
  in >> total >> resident;
  return static_cast<double>(resident) * static_cast<double>(sysconf(_SC_PAGESIZE)) / (1024 * 1024);
#endif
}

bool enoughMemory()
{
#ifdef _WIN32
  MEMORYSTATUSEX status{};
  status.dwLength = sizeof(status);
  return GlobalMemoryStatusEx(&status) && status.ullAvailPhys > 3ULL << 30;
#else
  return static_cast<double>(sysconf(_SC_AVPHYS_PAGES)) * static_cast<double>(sysconf(_SC_PAGESIZE)) > 3e9;
#endif
}

// Hands its sink out, so only the ring itself is measured.
class DirectSource final : public PacketSource {
public:
  bool attach(PacketSink& sink, MediaFormat& format, std::string&) override
  {
    sink_ = &sink;
    format.video.codec = "h264";
    format.video.fps = kFps;
    format.audio.resize(2);
    return true;
  }
  void detach(PacketSink&) override { sink_ = nullptr; }
  void deliver(const EncodedPacket& packet) { sink_->onPacket(packet); }

private:
  PacketSink* sink_ = nullptr;
};

EncodedPacket make(EncodedPacket::Kind kind, int track, int64_t index, int32_t length, int32_t rate)
{
  EncodedPacket packet;
  packet.kind = kind;
  packet.track = static_cast<uint8_t>(track);
  packet.keyframe = kind == EncodedPacket::Kind::Audio || index % (2 * kFps) == 0;
  packet.pts = packet.dts = index * length;
  packet.timebaseDen = rate;
  packet.duration = length;
  packet.dtsUs = replayRescale(packet.dts, rate, 1000000);
  return packet;
}

// Visits `seconds` of one video and two audio streams in time order.
template <class Visit> void stream(int seconds, Visit&& visit)
{
  int64_t audio = 0;
  for (int64_t frame = 0; frame < static_cast<int64_t>(seconds) * kFps; ++frame) {
    visit(make(EncodedPacket::Kind::Video, 0, frame, 1, kFps));
    for (; audio * 1024 * kFps < (frame + 1) * kRate; ++audio)
      for (int track = 0; track < 2; ++track)
        visit(make(EncodedPacket::Kind::Audio, track, audio, 1024, kRate));
  }
}

void ingest()
{
  section("ingest of 100000 packets, trimming to 60 s");
  DirectSource source;
  Config config;
  config.replay.maxSeconds = 60;
  config.replay.maxMb = 4096;
  EventLog log;
  ReplayRing ring(source, config, log.events());
  CHECK(ring.start());
  std::vector<EncodedPacket> packets;
  packets.reserve(110000);
  const uint8_t byte = 1;
  stream(700, [&](EncodedPacket packet) {
    packet.buffer = PacketBuffer::copyOf(&byte, 1);
    packets.push_back(std::move(packet));
  });
  packets.resize(std::min<size_t>(packets.size(), 100000));
  CHECK(packets.size() == 100000);
  std::vector<int64_t> times;
  times.reserve(packets.size());
  for (const auto& packet : packets) {
    const auto before = std::chrono::steady_clock::now();
    source.deliver(packet);
    times.push_back(std::chrono::nanoseconds(std::chrono::steady_clock::now() - before).count());
  }
  int64_t sum = 0;
  for (const int64_t time : times)
    sum += time;
  std::sort(times.begin(), times.end());
  const double average = static_cast<double>(sum) / static_cast<double>(times.size());
  std::printf("   per packet: average %.0f ns, 99.9%% %lld ns, max %lld ns\n", average,
              static_cast<long long>(times[times.size() * 999 / 1000]), static_cast<long long>(times.back()));
  CHECK(average < 20000); // about a thousandth of a frame; far above the real cost
}

void memory()
{
  section("five minutes at 16 Mbps with two 160 kbps tracks");
  if (!enoughMemory()) {
    std::printf("   skipped: less than 3 GB of memory is free\n");
    return;
  }
  DirectSource source;
  Config config;
  config.replay.maxSeconds = 300;
  config.replay.maxMb = 4096;
  EventLog log;
  ReplayRing ring(source, config, log.events());
  CHECK(ring.start());
  const std::vector<uint8_t> data(16000000 / 8 / kFps, 0x5a);
  const double before = privateMb();
  double payload = 0;
  stream(300, [&](EncodedPacket packet) {
    const size_t size = packet.kind == EncodedPacket::Kind::Video ? data.size() : 427;
    packet.buffer = PacketBuffer::copyOf(data.data(), size);
    payload += static_cast<double>(size) / (1024 * 1024);
    source.deliver(packet);
  });
  const double used = privateMb() - before;
  int seconds = 0;
  double reported = 0;
  ring.getStats(seconds, reported);
  std::printf("   payload %.1f MB, process memory %.1f MB (%+.2f%%), reported %.1f MB, %d s\n", payload, used,
              (used / payload - 1) * 100, reported, seconds);
  CHECK(seconds == 300);
  CHECK(used < payload * 1.05);
  CHECK(std::fabs(reported - used) < used * 0.03);
}

} // namespace

int main()
{
  ingest();
  memory();
  return finish();
}
