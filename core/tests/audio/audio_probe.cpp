// Records with the real audio engine and prints timing statistics.
//
//   shard_audio_probe [--seconds N] [--sources FILE.json] [--out DIR]
//   shard_audio_probe --list
//
// --sources takes the audioSources array of settings.json; without it the
// default output is recorded. --out writes one WAV file per mix; without it
// nothing is stored.
#include "audio/engine_impl.h"
#include "media/clock.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/resource.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace shard;
using namespace shard::audio;

namespace {

double processCpuSeconds()
{
#ifdef _WIN32
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
    return 0;
  const auto seconds = [](FILETIME time) {
    return static_cast<double>((static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime) * 1e-7;
  };
  return seconds(kernel) + seconds(user);
#else
  rusage usage = {};
  getrusage(RUSAGE_SELF, &usage);
  const auto seconds = [](timeval time) { return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_usec) * 1e-6; };
  return seconds(usage.ru_utime) + seconds(usage.ru_stime);
#endif
}

// 32-bit float stereo, little endian like every platform Shard builds for.
void writeWav(const std::filesystem::path& path, const std::vector<float>& samples)
{
  const auto bytes = static_cast<uint32_t>(samples.size() * sizeof(float));
  std::ofstream file(path, std::ios::binary);
  const auto put = [&](auto value) { file.write(reinterpret_cast<const char*>(&value), sizeof(value)); };
  file.write("RIFF", 4);
  put(static_cast<uint32_t>(36 + bytes));
  file.write("WAVEfmt ", 8);
  put(uint32_t{16});
  put(uint16_t{3}); // IEEE float
  put(uint16_t{2});
  put(uint32_t{48000});
  put(uint32_t{48000 * 8});
  put(uint16_t{8});
  put(uint16_t{32});
  file.write("data", 4);
  put(bytes);
  file.write(reinterpret_cast<const char*>(samples.data()), bytes);
  std::printf("%s %s\n", file ? "wrote" : "could not write", path.string().c_str());
}

const char* text(StreamState state)
{
  return state == StreamState::Capturing ? "capturing" : state == StreamState::Failed ? "failed" : "starting";
}

void printStreams(const std::vector<StreamDiagnostics>& streams)
{
  for (const StreamDiagnostics& stream : streams)
    std::printf("  %-40s %-9s mixes %02X  speed %+5.0f ppm  offset %+6.2f ms  delay %5.1f ms  gaps %u  resyncs %u  late %llu%s\n",
                stream.name.c_str(), text(stream.state), stream.mixes, stream.correctionPpm, stream.offsetMs, stream.delayMs,
                stream.gaps, stream.resyncs, static_cast<unsigned long long>(stream.lateFrames),
                stream.arrivalTimed ? "  arrival timed" : "");
}

} // namespace

int main(int argc, char** argv)
{
  double seconds = 10;
  std::string sourcesPath, outDirectory;
  for (int i = 1; i < argc; i++) {
    const std::string option = argv[i];
    if (option == "--list") {
      std::printf("%s\n", listAudioDevices().dump(2).c_str());
      return 0;
    }
    if (i + 1 < argc && option == "--seconds") {
      seconds = std::clamp(std::atof(argv[++i]), 0.5, 3600.0);
    } else if (i + 1 < argc && option == "--sources") {
      sourcesPath = argv[++i];
    } else if (i + 1 < argc && option == "--out") {
      outDirectory = argv[++i];
    } else {
      std::printf("usage: shard_audio_probe [--seconds N] [--sources FILE.json] [--out DIR] | --list\n");
      return 2;
    }
  }

  std::vector<AudioSourceConfig> sources;
  if (!sourcesPath.empty()) {
    std::ifstream file(sourcesPath);
    const nlohmann::json json = nlohmann::json::parse(file, nullptr, false);
    if (!json.is_array()) {
      std::printf("%s is not a JSON array of audio sources\n", sourcesPath.c_str());
      return 2;
    }
    for (const auto& source : json)
      sources.push_back(AudioSourceConfig::fromJson(source));
  }

  auto engine = createEngine(CaptureBackend::create());
  engine->setSources(sources);

  std::mutex mutex;
  std::vector<std::vector<float>> mixes(outDirectory.empty() ? 0 : kMaxMixes);
  for (auto& mix : mixes)
    mix.reserve(static_cast<size_t>((seconds + 1) * 48000) * 2);
  std::vector<double> latencies;
  latencies.reserve(static_cast<size_t>(seconds * 50) + 100);
  float peaks[kMaxMixes] = {};
  int64_t firstBlockUs = 0, firstSample = 0, next = 0;
  int jumps = 0;

  const double cpuBefore = processCpuSeconds();
  const int64_t started = mediaNowUs();
  const int sink = engine->addSink([&](const MixBlock& block) {
    const int64_t now = mediaNowUs();
    std::lock_guard<std::mutex> lock(mutex);
    if (!firstBlockUs) {
      firstBlockUs = now;
      firstSample = block.firstSample;
    }
    jumps += next && next != block.firstSample;
    next = block.firstSample + kBlockFrames;
    latencies.push_back(static_cast<double>(now) / 1000 - static_cast<double>(next) / 48);
    for (int mix = 0; mix < block.mixCount; mix++) {
      for (int i = 0; i < kBlockFrames * 2; i++)
        peaks[mix] = std::max(peaks[mix], std::abs(block.mixes[mix][i]));
      if (!mixes.empty())
        mixes[static_cast<size_t>(mix)].insert(mixes[static_cast<size_t>(mix)].end(), block.mixes[mix],
                                              block.mixes[mix] + kBlockFrames * 2);
    }
  });
  const double attachMs = static_cast<double>(mediaNowUs() - started) / 1000;
  const int64_t end = started + static_cast<int64_t>(seconds * 1e6);
  for (int64_t report = started + 10'000'000; mediaNowUs() < end;) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (mediaNowUs() >= report && report + 1'000'000 < end) {
      std::printf("after %lld s:\n", static_cast<long long>((report - started) / 1'000'000));
      printStreams(engine->streams());
      report += 10'000'000;
    }
  }
  const double cpu = processCpuSeconds() - cpuBefore;
  const double elapsed = static_cast<double>(mediaNowUs() - started) / 1e6;
  std::printf("at the end:\n");
  printStreams(engine->streams());
  engine->removeSink(sink);

  std::sort(latencies.begin(), latencies.end());
  const auto percentile = [&](double p) {
    return latencies.empty() ? 0 : latencies[static_cast<size_t>(p * static_cast<double>(latencies.size() - 1))];
  };
  std::printf("blocks: %zu in %.1f s, timeline jumps: %d\n", latencies.size(), elapsed, jumps);
  std::printf("addSink returned after %.2f ms, first block after %.1f ms\n", attachMs,
              static_cast<double>(firstBlockUs - started) / 1000);
  std::printf("block latency after its last sample: median %.2f ms, p99 %.2f ms, worst %.2f ms\n", percentile(0.5),
              percentile(0.99), percentile(1));
  std::printf("first sample at %.4f s on the media clock\n", static_cast<double>(firstSample) / 48000);
  std::printf("CPU: %.2f %% of one core\n", cpu / elapsed * 100);
  for (int mix = 0; mix < engine->mixCount(); mix++)
    std::printf("mix %d peak: %.1f dBFS\n", mix, 20 * std::log10(std::max(peaks[mix], 1e-9f)));

  if (!outDirectory.empty()) {
    std::filesystem::create_directories(outDirectory);
    for (int mix = 0; mix < engine->mixCount(); mix++)
      writeWav(std::filesystem::path(outDirectory) / ("mix" + std::to_string(mix) + ".wav"), mixes[static_cast<size_t>(mix)]);
  }
  return 0;
}
