// Placement, jitter, drift, gaps, stalls, late devices, live changes, gain and
// routing of the mixer, with synthetic sources and a simulated clock.
#include "audio_test.h"

#include "audio/format_converter.h"
#include "audio/mixer.h"
#include "audio/sinc_interpolator.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <limits>
#include <random>
#include <vector>

using namespace shard::audio;

namespace {

using Signal = std::function<float(double)>; // value at a media clock position

Signal sine(double frequency, double amplitude = 0.5)
{
  return [=](double at) {
    // Reduce first: positions are large.
    const double cycles = at * frequency / 48000;
    return static_cast<float>(amplitude * std::sin(2 * std::numbers::pi * (cycles - std::floor(cycles))));
  };
}

Signal constant(float value)
{
  return [=](double) { return value; };
}

// A device: its crystal, packet size, delivery latency and timestamp quality.
struct Device {
  Signal signal;
  double ppm = 0; // positive: produces more than 48000 samples per second
  uint32_t packetFrames = 480;
  double latency = 480;        // from the last sample of a packet to its arrival
  double latencyJitter = 0;    // added uniformly
  double timestampJitter = 0;  // uniform, both directions
  bool deviceTime = true;
  std::function<bool(double)> plays = [](double) { return true; }; // false: delivers nothing
  std::function<void(CapturePacket&)> tamper;

  double at = 0; // media position of the next sample

  std::mt19937 random{1234};
  std::vector<float> buffer;

  double noise(double range) { return range ? std::uniform_real_distribution<double>(-range, range)(random) : 0; }
};

// Runs a mixer against devices on a simulated clock.
class Simulation {
public:
  struct Entry {
    std::shared_ptr<SourceNode> node;
    Device device;
    CapturePacket pending;
    std::vector<float> samples;
    bool hasPending = false;
  };

  static constexpr int64_t kStart = 48000ll * 3600 * 24; // one day of uptime

  Simulation() { mixer.start(usOf(kStart)); }

  static int64_t usOf(int64_t samples) { return samples * 1000 / 48; }

  std::shared_ptr<SourceNode> add(Device device, double from = kStart)
  {
    device.at = from;
    auto entry = std::make_unique<Entry>();
    entry->node = std::make_shared<SourceNode>();
    entry->device = std::move(device);
    entries.push_back(std::move(entry));
    return entries.back()->node;
  }

  void graph(std::vector<MixInput> inputs, int mixCount = 2)
  {
    auto next = std::make_shared<MixGraph>();
    next->inputs = std::move(inputs);
    next->mixCount = mixCount;
    mixer.setGraph(next);
  }

  // Delivers everything that arrives before the next block is due, mixes it.
  const MixBlock& step(double lateWake = 0)
  {
    const double now = static_cast<double>(mixer.nextDueUs()) * 0.048 + lateWake;
    for (auto& entry : entries)
      deliver(*entry, now);
    return mixer.render();
  }

  Mixer mixer;
  std::vector<std::unique_ptr<Entry>> entries;

private:
  static void prepare(Entry& entry)
  {
    Device& device = entry.device;
    const double step = 1 / (1 + device.ppm * 1e-6);
    for (int skipped = 0; !device.plays(device.at); skipped++) {
      if (skipped == 1000) { // stopped for good
        entry.pending.arrivedAt = std::numeric_limits<double>::infinity();
        entry.hasPending = true;
        return;
      }
      device.at += device.packetFrames * step;
    }
    entry.samples.resize(static_cast<size_t>(device.packetFrames) * 2);
    for (uint32_t i = 0; i < device.packetFrames; i++)
      entry.samples[i * 2] = entry.samples[i * 2 + 1] = device.signal(device.at + i * step);
    CapturePacket& packet = entry.pending;
    packet = {};
    packet.samples = entry.samples.data();
    packet.frames = device.packetFrames;
    packet.capturedAt = device.at + device.noise(device.timestampJitter);
    packet.deviceTime = device.deviceTime;
    device.at += device.packetFrames * step;
    packet.arrivedAt = device.at + device.latency + std::abs(device.noise(device.latencyJitter));
    if (device.tamper)
      device.tamper(packet);
    entry.hasPending = true;
  }

  static void deliver(Entry& entry, double now)
  {
    for (;;) {
      if (!entry.hasPending)
        prepare(entry);
      if (entry.pending.arrivedAt > now)
        return;
      entry.node->feed.push(entry.pending);
      entry.hasPending = false;
    }
  }
};

// Distance in samples between a block and the ideal tone, from the phase.
// Unambiguous within half a period.
double phaseOffset(const float* stereo, int64_t firstSample, double frequency)
{
  double i = 0, q = 0;
  for (int n = 0; n < kBlockFrames; n++) {
    const double cycles = static_cast<double>(firstSample + n) * frequency / 48000;
    const double phase = 2 * std::numbers::pi * (cycles - std::floor(cycles));
    i += stereo[n * 2] * std::sin(phase);
    q += stereo[n * 2] * std::cos(phase);
  }
  return -std::atan2(q, i) / (2 * std::numbers::pi * frequency / 48000);
}

// Largest second difference relative to that of the pure tone. A step, a
// dropped or a repeated sample is far above 1.
class ClickDetector {
public:
  ClickDetector(double frequency, double amplitude)
  {
    const double w = 2 * std::numbers::pi * frequency / 48000;
    limit_ = amplitude * w * w;
  }
  void add(const float* stereo)
  {
    for (int n = 0; n < kBlockFrames; n++) {
      const double value = stereo[n * 2];
      if (seen_ >= 2)
        worst = std::max(worst, std::abs(value - 2 * b_ + a_) / limit_);
      a_ = b_;
      b_ = value;
      seen_++;
    }
  }
  void restart() { seen_ = 0; }
  double worst = 0;

private:
  double limit_ = 1, a_ = 0, b_ = 0;
  int64_t seen_ = 0;
};

void testInterpolator()
{
  // Whole positions pass through bit-exact; a fraction in between delays a tone
  // by exactly that fraction.
  constexpr uint64_t kMask = 1023;
  std::vector<float> ring((kMask + 1 + SincInterpolator::kTaps) * 2);
  const auto fill = [&](double frequency) {
    for (size_t i = 0; i < ring.size() / 2; i++)
      ring[i * 2] = ring[i * 2 + 1] = sine(frequency)(static_cast<double>(i));
  };
  fill(1000);
  std::vector<float> out(256 * 2);
  SincInterpolator::read(ring.data(), kMask, 100, 1, out.data(), 256);
  CHECK(std::memcmp(out.data(), ring.data() + 200, out.size() * sizeof(float)) == 0);

  for (const double frequency : {100.0, 1000.0, 10000.0, 18000.0}) {
    fill(frequency);
    double worst = 0;
    for (const double fraction : {0.1, 0.37, 0.5, 0.993}) {
      SincInterpolator::read(ring.data(), kMask, 100 + fraction, 1.0005, out.data(), 256);
      for (int i = 0; i < 256; i++)
        worst = std::max(worst, std::abs(static_cast<double>(out[static_cast<size_t>(i) * 2]) -
                                         sine(frequency)(100 + fraction + i * 1.0005)));
    }
    std::printf("interpolator error at %5.0f Hz: %.1f dBFS\n", frequency, decibels(worst));
    CHECK_VALUE(worst, worst < (frequency > 15000 ? 0.003 : 0.0001));
  }
}

void testPlacement()
{
  // A click recorded at a known time lands on exactly that sample, whatever
  // the packet boundaries and the delivery latency are.
  for (const uint32_t packetFrames : {128u, 441u, 480u, 1056u}) {
    Simulation sim;
    const int64_t click = Simulation::kStart + 30000;
    Device device;
    device.signal = [=](double at) { return std::llround(at) == click ? 0.5f : 0.0f; };
    device.packetFrames = packetFrames;
    device.latency = 300;
    auto node = sim.add(device);
    sim.graph({{node, 0b11, 1}});
    int64_t expected = sim.mixer.nextDueUs();
    for (int block = 0; block < 60; block++) {
      CHECK(std::abs(sim.mixer.nextDueUs() - expected) <= 1 + block); // blocks are due at a fixed rate
      expected += 21333;
      const MixBlock& out = sim.step();
      CHECK(out.mixCount == 2);
      for (int n = 0; n < kBlockFrames; n++) {
        const float want = out.firstSample + n == click ? 0.5f : 0.0f;
        if (out.mixes[0][n * 2] != want || out.mixes[1][n * 2 + 1] != want) {
          CHECK(!"click in the wrong place");
          break;
        }
      }
    }
  }
}

void testJitter()
{
  Simulation sim;
  Device device;
  device.signal = sine(440);
  device.timestampJitter = 144; // 3 ms
  device.latencyJitter = 400;
  auto node = sim.add(device);
  sim.graph({{node, 0b1, 1}});
  ClickDetector clicks(440, 0.5);
  double worst = 0;
  for (int block = 0; block < 3000; block++) {
    const MixBlock& out = sim.step();
    if (block < 2)
      continue;
    clicks.add(out.mixes[0]);
    if (block > 500)
      worst = std::max(worst, std::abs(phaseOffset(out.mixes[0], out.firstSample, 440)));
  }
  std::printf("jitter of 3 ms: offset below %.2f ms, click level %.3f\n", worst / 48, clicks.worst);
  CHECK_VALUE(worst, worst < 48);
  CHECK_VALUE(clicks.worst, clicks.worst < 1.05);
  CHECK(node->resyncs == 0 && node->gaps == 0);
  CHECK(node->lateFrames <= 144); // only what the jitter put before the first block
}

void testDrift()
{
#ifdef NDEBUG
  constexpr int kMinutes = 30;
#else
  constexpr int kMinutes = 2;
#endif
  for (const double ppm : {200.0, -200.0}) {
    Simulation sim;
    Device device;
    device.signal = sine(1000);
    device.ppm = ppm;
    device.timestampJitter = 24;
    device.latencyJitter = 200;
    auto node = sim.add(device);
    sim.graph({{node, 0b1, 1}});
    ClickDetector clicks(1000, 0.5);
    double worst = 0, last = 0;
    const int blocks = kMinutes * 60 * 48000 / kBlockFrames;
    for (int block = 0; block < blocks; block++) {
      const MixBlock& out = sim.step();
      if (block < 2)
        continue;
      clicks.add(out.mixes[0]);
      last = phaseOffset(out.mixes[0], out.firstSample, 1000);
      worst = std::max(worst, std::abs(last));
    }
    std::printf("drift %+.0f ppm, %d min: worst offset %.3f ms, at the end %.3f ms, click level %.3f, speed %+.0f ppm\n",
                ppm, kMinutes, worst / 48, last / 48, clicks.worst, node->correctionPpm.load());
    CHECK_VALUE(worst, worst < 48); // 1 ms; a frame at 60 fps is 16.7 ms
    CHECK_VALUE(clicks.worst, clicks.worst < 1.05);
    CHECK(std::abs(node->correctionPpm - ppm) < 40);
    CHECK(node->resyncs == 0 && node->gaps == 0);
  }
}

void testArrivalTiming()
{
  // A driver without timestamps, and one whose timestamps are garbage.
  for (const bool garbage : {false, true}) {
    Simulation sim;
    Device device;
    device.signal = sine(100);
    device.deviceTime = garbage;
    if (garbage)
      device.tamper = [](CapturePacket& packet) { packet.capturedAt = 12345; };
    device.latency = 240;
    device.latencyJitter = 400;
    auto node = sim.add(device);
    sim.graph({{node, 0b1, 1}});
    ClickDetector clicks(100, 0.5);
    double worst = 0;
    for (int block = 0; block < 2000; block++) {
      const MixBlock& out = sim.step();
      if (block < 40)
        continue;
      clicks.add(out.mixes[0]);
      worst = std::max(worst, std::abs(phaseOffset(out.mixes[0], out.firstSample, 100)));
    }
    std::printf("arrival timing: offset below %.1f ms, click level %.3f\n", worst / 48, clicks.worst);
    CHECK(node->arrivalTimed);
    CHECK_VALUE(worst, worst < 960); // the latency itself is unknowable
    CHECK_VALUE(clicks.worst, clicks.worst < 1.1);
  }
}

void testGapAndStall()
{
  Simulation sim;
  const double gapStart = Simulation::kStart + 48000;
  const double gapEnd = gapStart + 24000;
  const double stallStart = gapStart + 96000;
  Device loopback; // goes quiet like an output device with nothing playing
  loopback.signal = [=](double at) { return at >= gapStart - 480 && at < gapStart ? 0.0f : sine(1000)(at); };
  loopback.plays = [=](double at) { return (at < gapStart || at >= gapEnd) && at < stallStart; };
  Device steady;
  steady.signal = constant(0.25f);
  auto a = sim.add(loopback);
  auto b = sim.add(steady);
  sim.graph({{a, 0b01, 1}, {b, 0b10, 1}});
  int64_t next = 0;
  for (int block = 0; block < 400; block++) {
    const MixBlock& out = sim.step();
    CHECK(!next || out.firstSample == next);
    next = out.firstSample + kBlockFrames;
    for (int n = 0; n < kBlockFrames; n++) {
      const double at = static_cast<double>(out.firstSample + n);
      const bool silent = (at >= gapStart && at < gapEnd) || at >= stallStart;
      const float value = out.mixes[0][n * 2];
      // The other source is never disturbed.
      if (block > 2 && out.mixes[1][n * 2] != 0.25f) {
        CHECK(!"the steady source was disturbed");
        block = 400;
        break;
      }
      if (silent && value != 0) {
        CHECK(!"sound in a gap");
        break;
      }
      // Back in place right after the gap, except for the edge ramp.
      if (at > gapEnd + 200 && at < stallStart - 2000 && std::abs(value - sine(1000)(at)) > 1e-4) {
        CHECK(!"wrong position after the gap");
        block = 400;
        break;
      }
    }
  }
  CHECK(a->gaps == 2);
  CHECK(b->gaps == 0 && b->lateFrames == 0);
}

void testLateDevice()
{
  // Delivers 120 ms after capture: far beyond the mix latency. It settles at a
  // constant extra delay and plays without interruption; a normal source keeps
  // its exact position.
  Simulation sim;
  Device late;
  late.signal = sine(1000);
  late.latency = 5760;
  late.latencyJitter = 48;
  Device steady;
  steady.signal = sine(440);
  auto a = sim.add(late);
  auto b = sim.add(steady);
  sim.graph({{a, 0b01, 1}, {b, 0b10, 1}});
  ClickDetector clicks(1000, 0.5);
  int silentBlocks = 0;
  for (int block = 0; block < 1500; block++) {
    const MixBlock& out = sim.step();
    if (block > 20)
      CHECK(std::abs(phaseOffset(out.mixes[1], out.firstSample, 440)) < 0.5);
    if (block > 30) {
      clicks.add(out.mixes[0]);
      silentBlocks += toneAmplitude(out.mixes[0], kBlockFrames, 1000) < 0.45;
    }
  }
  std::printf("late device: played %.1f ms late\n", a->delayMs.load());
  CHECK(silentBlocks == 0);
  CHECK_VALUE(clicks.worst, clicks.worst < 1.05);
  CHECK_VALUE(a->delayMs, a->delayMs > 80 && a->delayMs < 100); // 120 - 40 + margin
  CHECK(b->delayMs == 0);

  // Once the device delivers in time again, the extra delay goes away.
  sim.entries[0]->device.latency = 480;
  for (int block = 0; block < 48000 / kBlockFrames * 600; block++)
    sim.step();
  CHECK_VALUE(a->delayMs, a->delayMs < 10);
}

void testGlitches()
{
  // One wrong timestamp is ignored; lost samples reported by the device move
  // the stream to its new place.
  Simulation sim;
  Device device;
  device.signal = sine(1000);
  int packetIndex = 0;
  device.tamper = [&](CapturePacket& packet) {
    if (++packetIndex == 100)
      packet.capturedAt += 2000;
    if (packetIndex == 300)
      packet.discontinuity = true;
  };
  const double lostAt = Simulation::kStart + 299 * 480;
  device.plays = [=](double at) { return at < lostAt || at >= lostAt + 480; };
  auto node = sim.add(device);
  sim.graph({{node, 0b1, 1}});
  ClickDetector clicks(1000, 0.5);
  for (int block = 0; block < 300; block++) {
    const MixBlock& out = sim.step();
    const double at = static_cast<double>(out.firstSample);
    if (block > 2 && at + kBlockFrames < lostAt)
      clicks.add(out.mixes[0]);
    if (block > 2 && (at + kBlockFrames < lostAt || at > lostAt + 480))
      CHECK(std::abs(phaseOffset(out.mixes[0], out.firstSample, 1000)) < 0.1);
  }
  CHECK_VALUE(clicks.worst, clicks.worst < 1.05);
  CHECK(node->resyncs == 1);
}

void testStalledMixer()
{
  // The mix thread was held up for 300 ms: nothing is lost, blocks stay
  // contiguous, and the position is unchanged.
  Simulation sim;
  Device device;
  device.signal = sine(1000);
  auto node = sim.add(device);
  sim.graph({{node, 0b1, 1}});
  ClickDetector clicks(1000, 0.5);
  for (int block = 0; block < 300; block++) {
    const double lateWake = block >= 100 && block < 114 ? (114 - block) * 1024.0 : 0;
    const MixBlock& out = sim.step(lateWake);
    if (block > 2)
      clicks.add(out.mixes[0]);
    if (block > 2)
      CHECK(std::abs(phaseOffset(out.mixes[0], out.firstSample, 1000)) < 0.1);
  }
  CHECK_VALUE(clicks.worst, clicks.worst < 1.05);
  CHECK(node->resyncs == 0 && node->gaps == 0 && node->lateFrames == 0);

  // A sleeping machine skips ahead instead, on the same block grid.
  const int64_t now = sim.mixer.nextDueUs();
  CHECK(sim.mixer.skipAfterPause(now + 4'000'000) == 0);
  CHECK(sim.mixer.skipAfterPause(now + 3'600'000'000) > 160000);
  CHECK(sim.mixer.render().firstSample % kBlockFrames == 0);
}

void testGainAndRouting()
{
  Simulation sim;
  std::vector<MixInput> inputs;
  // Rows as powers of two, routed like the engine does it. The last two share
  // a mix, because there is one more than there are tracks.
  constexpr int kRows = static_cast<int>(shard::kMaxAudioRows) + 1;
  for (int row = 0; row < kRows; row++) {
    Device device;
    device.signal = constant(std::ldexp(1.0f, -row - 2));
    inputs.push_back({sim.add(device), shard::audioMixersForRow(static_cast<size_t>(row)), 1});
  }
  sim.graph(inputs, kMaxMixes);
  for (int block = 0; block < 10; block++)
    sim.step();
  {
    const MixBlock& out = sim.step();
    CHECK(out.mixCount == kMaxMixes);
    float expected[kMaxMixes] = {};
    for (int row = 0; row < kRows; row++) {
      expected[0] += std::ldexp(1.0f, -row - 2);
      expected[std::min(row + 1, kMaxMixes - 1)] += std::ldexp(1.0f, -row - 2);
    }
    for (int mix = 0; mix < kMaxMixes; mix++)
      CHECK_VALUE(out.mixes[mix][500], out.mixes[mix][500] == expected[mix] && out.mixes[mix][501] == expected[mix]);
  }

  // Gain is a linear factor and changes without a step.
  inputs[0].gain = 2;
  inputs[1].gain = 0;
  sim.graph(inputs, kMaxMixes);
  {
    const MixBlock& out = sim.step();
    float steepest = 0;
    for (int n = 1; n < kBlockFrames; n++)
      steepest = std::max(steepest, std::abs(out.mixes[1][n * 2] - out.mixes[1][n * 2 - 2]));
    CHECK_VALUE(steepest, steepest < 0.001);
  }
  {
    const MixBlock& out = sim.step();
    CHECK(out.mixes[1][0] == 0.5f);
    CHECK(out.mixes[2][0] == 0);
  }

  // The sum is clamped and NaN becomes silence, as libobs feeds its encoders.
  inputs[0].gain = 8;
  sim.graph(inputs, kMaxMixes);
  sim.step();
  CHECK(sim.step().mixes[0][0] == 1.0f);
  sim.entries[0]->device.signal = constant(std::nanf(""));
  for (int block = 0; block < 5; block++)
    sim.step();
  CHECK(sim.step().mixes[1][0] == 0);
}

void testLiveReconfiguration()
{
  Simulation sim;
  Device tone, other;
  tone.signal = sine(1000);
  other.signal = sine(440, 0.25);
  auto a = sim.add(tone);
  auto b = sim.add(other);
  sim.graph({{a, 0b011, 1}, {b, 0b101, 1}}, 3);
  ClickDetector kept(1000, 0.5);
  ClickDetector removed(440, 0.25);
  int64_t next = 0;
  for (int block = 0; block < 200; block++) {
    if (block == 100)
      sim.graph({{a, 0b011, 1}}, 2); // the other row is removed
    const MixBlock& out = sim.step();
    CHECK(!next || out.firstSample == next);
    next = out.firstSample + kBlockFrames;
    CHECK(out.mixCount == (block < 100 ? 3 : 2));
    if (block < 3)
      continue;
    kept.add(out.mixes[1]);
    CHECK(std::abs(phaseOffset(out.mixes[1], out.firstSample, 1000)) < 0.1);
    if (block == 100) {
      // It fades out in the master instead of stopping.
      std::vector<float> rest(out.mixes[0], out.mixes[0] + kBlockFrames * 2);
      for (size_t i = 0; i < rest.size(); i++)
        rest[i] -= out.mixes[1][i];
      removed.add(rest.data());
      CHECK(std::abs(rest[rest.size() - 2]) < 0.002f);
    }
    if (block > 100)
      CHECK(std::memcmp(out.mixes[0], out.mixes[1], kBlockFrames * 2 * sizeof(float)) == 0);
  }
  CHECK_VALUE(kept.worst, kept.worst < 1.05);
  CHECK_VALUE(removed.worst, removed.worst < 1.5);
}

void testConverter()
{
  std::string error;
  const auto run = [&](const CaptureFormat& format, const std::vector<float>& frame) {
    FormatConverter converter;
    CHECK(converter.configure(format, error));
    std::vector<float> input;
    for (int i = 0; i < 4800; i++)
      input.insert(input.end(), frame.begin(), frame.end());
    const auto result = converter.convert(input.data(), 4800);
    CHECK(result.frames > 4000);
    return std::pair{result.samples[result.frames], result.samples[result.frames + 1]};
  };
  const auto close = [](float a, double b) { return std::abs(a - b) < 1e-4; };
  // Mono reaches both sides at full level.
  const auto mono = run({48000, 1, false}, {0.5f});
  CHECK(close(mono.first, 0.5) && close(mono.second, 0.5));
  // Surround folds down without normalization: FL + 0.707 FC + 0.707 BL.
  const auto surround = run({48000, 6, false}, {0.1f, 0.2f, 0.3f, 0.9f, 0.05f, 0.06f});
  CHECK(close(surround.first, 0.1 + 0.7071 * (0.3 + 0.05)) && close(surround.second, 0.2 + 0.7071 * (0.3 + 0.06)));
  // A 16-channel interface contributes its main pair.
  std::vector<float> many(16, 0.9f);
  many[0] = 0.1f;
  many[1] = 0.2f;
  const auto wide = run({48000, 16, false}, many);
  CHECK(close(wide.first, 0.1) && close(wide.second, 0.2));

  // 44.1 kHz: the reported delay puts every output sample at its capture time.
  FormatConverter converter;
  CHECK(converter.configure({44100, 2, false}, error));
  int64_t input = 0;
  double worst = 0;
  for (int packet = 0; packet < 100; packet++) {
    std::vector<float> samples(882);
    for (size_t i = 0; i < 441; i++)
      samples[i * 2] = samples[i * 2 + 1] = sine(1000)(static_cast<double>(input + static_cast<int64_t>(i)) * 48000 / 44100);
    const auto result = converter.convert(samples.data(), 441);
    const double first = static_cast<double>(input) * 48000 / 44100 - result.delayFrames;
    for (uint32_t i = 0; packet > 2 && i < result.frames; i++)
      worst = std::max(worst, std::abs(static_cast<double>(result.samples[i * 2]) - sine(1000)(first + i)));
    input += 441;
  }
  std::printf("44.1 kHz conversion: largest error %.1f dBFS\n", decibels(worst));
  CHECK_VALUE(worst, worst < 0.05); // less than one sample of displacement
}

} // namespace

int main()
{
  testInterpolator();
  testPlacement();
  testJitter();
  testDrift();
  testArrivalTiming();
  testGapAndStall();
  testLateDevice();
  testGlitches();
  testStalledMixer();
  testGainAndRouting();
  testLiveReconfiguration();
  testConverter();
  return testResult("audio mixer");
}
