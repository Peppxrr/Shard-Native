// The WASAPI backend against real hardware: two helper processes play quiet
// tones of different frequencies on the default output device, and each kind
// of capture must contain exactly the tones it should. Skips (77) on machines
// without a usable output device.
//
// Only the level of the two test tones is evaluated; nothing is stored.
#include "audio_test.h"

#include "audio/engine_impl.h"
#include "media/clock.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace shard;
using namespace shard::audio;
using namespace std::chrono_literals;

namespace {

// High, where music and voices the maintainer may be listening to have little
// energy.
constexpr double kToneA = 13000;
constexpr double kToneB = 15000;
constexpr double kLevelDb = -40;
constexpr int kToneMs = 2000;
// Real devices are within 20 ms. A virtual device can stall and shift its play
// position, which is the reference here, by tens of milliseconds.
constexpr double kTimingToleranceMs = 100;

// A helper process playing one tone, in a job so it cannot outlive the test.
class Tone {
public:
  Tone(const wchar_t* name, double frequency)
  {
    wchar_t self[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    const std::wstring exe = std::filesystem::path(self).replace_filename(name).wstring();
    std::wstring command = L"\"" + exe + L"\" " + std::to_wstring(frequency) + L" " + std::to_wstring(kLevelDb) + L" " +
                           std::to_wstring(kToneMs);
    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    SECURITY_ATTRIBUTES inherit = {sizeof(inherit), nullptr, TRUE};
    HANDLE write = nullptr;
    CreatePipe(&output_, &write, &inherit, 0);
    SetHandleInformation(output_, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = write;
    PROCESS_INFORMATION info = {};
    if (CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                       nullptr, &startup, &info)) {
      AssignProcessToJobObject(job_, info.hProcess);
      ResumeThread(info.hThread);
      CloseHandle(info.hThread);
      process_ = info.hProcess;
      pid_ = info.dwProcessId;
    }
    CloseHandle(write);
  }
  ~Tone()
  {
    if (process_)
      CloseHandle(process_);
    CloseHandle(output_);
    CloseHandle(job_);
  }
  Tone(const Tone&) = delete;
  Tone& operator=(const Tone&) = delete;

  uint32_t pid() const { return pid_; }
  // Media clock time of the first audible sample; 0 when the helper ended
  // without playing.
  int64_t onsetUs()
  {
    std::string text;
    char c = 0;
    DWORD read = 0;
    while (ReadFile(output_, &c, 1, &read, nullptr) && read && c != '\n')
      text += c;
    return text.rfind("ONSET ", 0) == 0 ? std::atoll(text.c_str() + 6) : 0;
  }
  int wait()
  {
    DWORD code = 1;
    if (!process_ || WaitForSingleObject(process_, 10000) != WAIT_OBJECT_0 || !GetExitCodeProcess(process_, &code))
      return -1;
    return static_cast<int>(code);
  }

private:
  HANDLE job_ = nullptr;
  HANDLE process_ = nullptr;
  HANDLE output_ = nullptr;
  uint32_t pid_ = 0;
};

// Audio laid out by media clock time.
struct Recording {
  int64_t origin = 0;
  std::vector<float> samples;

  explicit Recording(double seconds)
    : origin(static_cast<int64_t>(mediaSamplesFromUs(static_cast<double>(mediaNowUs())))),
      samples(static_cast<size_t>(seconds * 48000) * 2)
  {
  }
  void write(int64_t at, const float* data, uint32_t frames)
  {
    for (uint32_t i = 0; i < frames; i++) {
      const int64_t index = at + i - origin;
      if (index < 0 || index * 2 + 1 >= static_cast<int64_t>(samples.size()))
        continue;
      samples[static_cast<size_t>(index) * 2] = data ? data[i * 2] : 0;
      samples[static_cast<size_t>(index) * 2 + 1] = data ? data[i * 2 + 1] : 0;
    }
  }
  // Level of a tone between two media clock times.
  double level(double frequency, int64_t fromUs, int64_t toUs) const
  {
    const auto from = static_cast<int64_t>(mediaSamplesFromUs(static_cast<double>(fromUs))) - origin;
    const auto to = static_cast<int64_t>(mediaSamplesFromUs(static_cast<double>(toUs))) - origin;
    if (from < 0 || to * 2 > static_cast<int64_t>(samples.size()) || to <= from)
      return 1;
    return toneAmplitude(samples.data() + from * 2, static_cast<size_t>(to - from), frequency);
  }
  // Median over 50 ms pieces, so one glitch of the device does not decide.
  double typicalLevel(double frequency, int64_t fromUs, int64_t toUs) const
  {
    std::vector<double> levels;
    for (int64_t at = fromUs; at + 50'000 <= toUs; at += 50'000)
      levels.push_back(level(frequency, at, at + 50'000));
    if (levels.empty())
      return 1;
    std::nth_element(levels.begin(), levels.begin() + levels.size() / 2, levels.end());
    return levels[levels.size() / 2];
  }
  // Media clock time at which the tone starts: walking back from a moment it
  // plays, where a 5 ms window holds half of its level. Other audio before the
  // tone does not matter.
  int64_t onsetUs(double frequency, int64_t playingUs) const
  {
    constexpr int64_t kWindow = 240;
    auto at = static_cast<int64_t>(mediaSamplesFromUs(static_cast<double>(playingUs))) - origin;
    if (at < 0 || (at + 4800) * 2 > static_cast<int64_t>(samples.size()))
      return 0;
    const double half = toneAmplitude(samples.data() + at * 2, 4800, frequency) / 2;
    while (at > 0 && toneAmplitude(samples.data() + at * 2, kWindow, frequency) > half)
      at -= 12;
    // The middle of the window is the middle of the 5 ms fade.
    return static_cast<int64_t>(static_cast<double>(at + kWindow / 2 + origin) / 0.048) - 2500;
  }
};

struct Captured {
  std::string name;
  StreamSpec spec;
  StreamFeed feed;
  std::unique_ptr<CaptureStream> stream;
  std::unique_ptr<Recording> recording;
  int64_t next = 0;
  uint32_t packets = 0;
  double worstLatencyMs = 0;
  double latencySumMs = 0;

  void drain()
  {
    CapturePacket packet;
    while (feed.front(packet)) {
      // Seamless like the engine; timestamps of virtual devices jitter.
      const int64_t at = std::llround(packet.capturedAt);
      if (packet.discontinuity || std::abs(at - next) > 1200)
        next = at;
      recording->write(next, packet.samples, packet.frames);
      next += packet.frames;
      const double latency = (packet.arrivedAt - packet.capturedAt - packet.frames) / 48;
      worstLatencyMs = packets ? std::max(worstLatencyMs, latency) : latency;
      latencySumMs += latency;
      packets++;
      feed.pop();
    }
  }
};

// Process loopback has exactly what the application played. A device's own mix
// went through its volume limiter and effects.
bool loud(double level, double toleranceDb = 1)
{
  return std::abs(decibels(level) - kLevelDb) < toleranceDb;
}

bool silent(double level)
{
  return decibels(level) < kLevelDb - 30;
}

// Include, exclude and device captures directly on the backend.
bool testCaptureKinds()
{
  auto backend = CaptureBackend::create();
  if (!backend->processLoopbackSupported()) {
    std::printf("skipped: no process loopback on this Windows version\n");
    return false;
  }
  Tone a(L"shard_audio_tone_a.exe", kToneA);
  Tone b(L"shard_audio_tone_b.exe", kToneB);
  CHECK(a.pid() && b.pid());

  std::vector<std::unique_ptr<Captured>> all;
  const auto open = [&](const char* name, StreamSpec spec) {
    auto captured = std::make_unique<Captured>();
    captured->name = name;
    captured->spec = std::move(spec);
    captured->recording = std::make_unique<Recording>(6);
    captured->stream = backend->open(captured->spec, name, captured->feed);
    all.push_back(std::move(captured));
    return all.back().get();
  };
  Captured* includeA = open("include A", {StreamSpec::Kind::ProcessTree, {}, {a.pid(), 0}});
  Captured* includeB = open("include B", {StreamSpec::Kind::ProcessTree, {}, {b.pid(), 0}});
  Captured* exceptA = open("exclude A", {StreamSpec::Kind::ExceptProcessTree, {}, {a.pid(), 0}});
  Captured* device = open("device", {StreamSpec::Kind::Output, "default", {}});

  const int64_t end = mediaNowUs() + 3'600'000;
  while (mediaNowUs() < end) {
    for (auto& captured : all)
      captured->drain();
    std::this_thread::sleep_for(5ms);
  }
  const int64_t onsetA = a.onsetUs(), onsetB = b.onsetUs();
  const int exitA = a.wait(), exitB = b.wait();
  if (exitA == 77 || exitB == 77) {
    std::printf("skipped: no usable default output device\n");
    return false;
  }
  CHECK(exitA == 0 && exitB == 0 && onsetA && onsetB);

  // The middle of the time both tones play.
  const int64_t from = std::max(onsetA, onsetB) + 600'000;
  const int64_t to = std::min(onsetA, onsetB) + kToneMs * 1000LL - 300'000;
  for (auto& captured : all) {
    captured->stream.reset();
    captured->drain();
    const double levelA = captured->recording->typicalLevel(kToneA, from, to);
    const double levelB = captured->recording->typicalLevel(kToneB, from, to);
    std::printf("%-10s A %6.1f dBFS, B %6.1f dBFS, %u packets, latency mean %.1f ms, worst %.1f ms\n",
                captured->name.c_str(), decibels(levelA), decibels(levelB), captured->packets,
                captured->packets ? captured->latencySumMs / captured->packets : 0, captured->worstLatencyMs);
    const bool wantsA = captured.get() == includeA || captured.get() == device;
    const bool wantsB = captured.get() != includeA;
    const double tolerance = captured.get() == device ? 20 : 1;
    CHECK_VALUE(decibels(levelA), wantsA ? loud(levelA, tolerance) : silent(levelA));
    CHECK_VALUE(decibels(levelB), wantsB ? loud(levelB, tolerance) : silent(levelB));
    CHECK(captured->packets > 0);
  }
  const auto onsetMs = [&](Captured* captured, double tone, int64_t played) {
    return static_cast<double>(captured->recording->onsetUs(tone, from) - played) / 1000;
  };
  const double timing[] = {onsetMs(includeA, kToneA, onsetA), onsetMs(includeB, kToneB, onsetB),
                           onsetMs(exceptA, kToneB, onsetB)};
  std::printf("captured relative to playback: include A %.1f ms, include B %.1f ms, exclude A %.1f ms, device %.1f ms\n",
              timing[0], timing[1], timing[2], onsetMs(device, kToneA, onsetA));
  // The device's own loopback is only printed: the Voicemeeter driver delivers
  // audio up to 450 ms late with current timestamps. Real devices are 20 ms
  // early, because loopback is tapped ahead of the hardware buffer.
  for (const double ms : timing)
    CHECK_VALUE(ms, std::abs(ms) < kTimingToleranceMs);
  return true;
}

// The whole engine: App A isolated, Desktop without it, both once in the
// master, all on the media clock.
void testIsolatedTracks()
{
  auto engine = createEngine(CaptureBackend::create());
  AudioSourceConfig desktop;
  desktop.kind = "output";
  desktop.id = "default";
  desktop.name = "Desktop";
  AudioSourceConfig app;
  app.kind = "process";
  app.window = "::shard_audio_tone_a.exe";
  app.name = "Tone A";
  app.excludeFromDesktop = true;
  engine->setSources({desktop, app});

  std::mutex mutex;
  std::vector<Recording> mixes(3, Recording(7));
  int64_t next = 0;
  bool contiguous = true;
  engine->addSink([&](const MixBlock& block) {
    std::lock_guard<std::mutex> lock(mutex);
    contiguous &= !next || next == block.firstSample;
    next = block.firstSample + kBlockFrames;
    for (int mix = 0; mix < std::min(block.mixCount, 3); mix++)
      mixes[static_cast<size_t>(mix)].write(block.firstSample, block.mixes[mix], kBlockFrames);
  });
  std::this_thread::sleep_for(500ms);

  Tone a(L"shard_audio_tone_a.exe", kToneA);
  Tone b(L"shard_audio_tone_b.exe", kToneB);
  const int64_t onsetA = a.onsetUs(), onsetB = b.onsetUs();
  CHECK(a.wait() == 0 && b.wait() == 0 && onsetA && onsetB);
  std::this_thread::sleep_for(200ms);
  for (const StreamDiagnostics& stream : engine->streams())
    std::printf("stream %-28s delay %.1f ms, offset %.2f ms, correction %.0f ppm, resyncs %u, late %llu\n",
                stream.name.c_str(), stream.delayMs, stream.offsetMs, stream.correctionPpm, stream.resyncs,
                static_cast<unsigned long long>(stream.lateFrames));
  engine.reset();

  CHECK(contiguous);
  const int64_t from = std::max(onsetA, onsetB) + 600'000;
  const int64_t to = std::min(onsetA, onsetB) + kToneMs * 1000LL - 300'000;
  const char* names[] = {"master", "Desktop", "Tone A"};
  for (size_t mix = 0; mix < mixes.size(); mix++) {
    const double levelA = mixes[mix].typicalLevel(kToneA, from, to);
    const double levelB = mixes[mix].typicalLevel(kToneB, from, to);
    std::printf("mix %-8s A %6.1f dBFS, B %6.1f dBFS\n", names[mix], decibels(levelA), decibels(levelB));
    CHECK_VALUE(decibels(levelA), mix != 1 ? loud(levelA) : silent(levelA));
    CHECK_VALUE(decibels(levelB), mix != 2 ? loud(levelB) : silent(levelB));
  }
  // End to end: capture timestamps, mixer and block numbering.
  const double timingA = static_cast<double>(mixes[2].onsetUs(kToneA, from) - onsetA) / 1000;
  const double timingB = static_cast<double>(mixes[1].onsetUs(kToneB, from) - onsetB) / 1000;
  std::printf("recorded relative to playback: Tone A %.1f ms, Desktop %.1f ms\n", timingA, timingB);
  CHECK_VALUE(timingA, std::abs(timingA) < kTimingToleranceMs);
  CHECK_VALUE(timingB, std::abs(timingB) < kTimingToleranceMs);
}

void testDeviceList()
{
  const nlohmann::json devices = listAudioDevices();
  CHECK(devices.is_array());
  int inputs = 0, outputs = 0;
  bool seenInput = false;
  for (const auto& device : devices) {
    CHECK(device.size() == 4 && device["id"].is_string() && device["name"].is_string() &&
          device["isInput"].is_boolean() && device["isVoicemeeter"].is_boolean());
    CHECK(!device["id"].get<std::string>().empty() && !device["name"].get<std::string>().empty());
    const bool input = device["isInput"];
    CHECK(input || !seenInput); // outputs first
    seenInput |= input;
    (input ? inputs : outputs)++;
  }
  std::printf("devices: %d outputs, %d inputs\n", outputs, inputs);
}

} // namespace

int main()
{
  testDeviceList();
  if (!testCaptureKinds())
    return g_failures ? 1 : 77;
  testIsolatedTracks();
  return testResult("wasapi");
}
