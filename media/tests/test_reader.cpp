// Frame-exact reading, stills, probing and waveforms on generated clips.
#include "audio_mixer.h"
#include "fixture.h"
#include "hw_device.h"
#include "pixels.h"
#include "shard/media/log.h"
#include "shard/media/previews.h"
#include "test_util.h"
#include "video_reader.h"

#include <chrono>
#include <cmath>
#include <cstring>

using namespace shard::media;
using fixture::utf8;
using Clock = std::chrono::steady_clock;

namespace {

const auto never = [] { return false; };

double milliseconds(Clock::time_point since)
{
  return std::chrono::duration<double, std::milli>(Clock::now() - since).count();
}

std::filesystem::path makeClip(const shardtest::TempDir& dir, const char* name, const fixture::Options& options)
{
  const auto path = dir.path / std::filesystem::path(name);
  std::string error;
  if (!fixture::writeClip(path, options, error)) {
    std::fprintf(stderr, "skipping %s: %s\n", name, error.c_str());
    return {};
  }
  return path;
}

int numberAt(VideoReader& reader, double seconds)
{
  if (!reader.seek(seconds))
    return -2;
  ff::FramePtr frame;
  return reader.next(frame, never) == VideoReader::Result::Frame ? fixture::frameNumber(*frame) : -3;
}

// Every kind of seek must land on the frame on screen at that time.
void testSeeks(const std::filesystem::path& path, const fixture::Options& options, const ff::BufferRef& device,
               const char* what)
{
  VideoReader reader;
  std::string error;
  VideoReaderOptions readerOptions;
  readerOptions.device = device;
  readerOptions.heldFrames = 4;
  if (!reader.open(utf8(path), readerOptions, error)) {
    shardtest::reportFailure(__FILE__, __LINE__, std::string(what) + ": " + error);
    return;
  }
  const double fps = options.fps;
  const auto shownAt = [&](int number) {
    while (number > 0 && options.dropped.contains(number))
      number--;
    return number;
  };
  // Backwards, forwards, within and across groups of pictures, the first and
  // the last frame.
  for (const int number : {0, 5, 61, 60, 59, 121, 30, 31, 32, 90, 179, 1, options.frames - 1, 0}) {
    if (number >= options.frames)
      continue;
    CHECK_EQ(numberAt(reader, number / fps), shownAt(number));
    CHECK_EQ(numberAt(reader, (number + 0.6) / fps), shownAt(number));
  }
  // After a seek, decoding goes on frame by frame to the end.
  CHECK(reader.seek(50 / fps));
  ff::FramePtr frame;
  int expected = 50;
  while (reader.next(frame, never) == VideoReader::Result::Frame) {
    while (options.dropped.contains(expected))
      expected++;
    CHECK_EQ(fixture::frameNumber(*frame), expected);
    CHECK(std::abs(reader.seconds(*frame) - expected / fps) < 0.001);
    expected++;
  }
  CHECK_EQ(expected, options.frames);
  CHECK_EQ(reader.hardware(), static_cast<bool>(device));
  std::printf("%s: %s ok\n", what, reader.decoderName().c_str());
}

void testReader(const shardtest::TempDir& dir)
{
  fixture::Options h264;
  h264.fragmented = false;
  const auto plain = makeClip(dir, "h264.mp4", h264);

  fixture::Options gaps = h264;
  gaps.dropped = {20, 21, 22, 47, 61, 62, 100};
  const auto dropped = makeClip(dir, "gaps.mp4", gaps);

  fixture::Options hevc = h264;
  hevc.encoder = "libx265";
  hevc.width = 640;
  hevc.height = 360;
  const auto hevcPath = makeClip(dir, "hevc.mp4", hevc);

  fixture::Options hevc10 = hevc;
  hevc10.tenBit = true;
  const auto hevc10Path = makeClip(dir, "hevc10.mp4", hevc10);

  fixture::Options av1 = hevc;
  av1.encoder = "libsvtav1";
  av1.bframes = 0;
  const auto av1Path = makeClip(dir, "av1.mp4", av1);

  fixture::Options fragmented = h264;
  fragmented.fragmented = true;
  const auto fragmentedPath = makeClip(dir, "fragmented.mp4", fragmented);

  // Hardware decoders have a minimum size above the small clips.
  fixture::Options big = h264;
  big.width = 1280;
  big.height = 720;
  big.dropped = {33};
  const auto bigPath = makeClip(dir, "h264-720p.mp4", big);

  testSeeks(plain, h264, {}, "h264");
  testSeeks(dropped, gaps, {}, "h264 with dropped frames");
  testSeeks(hevcPath, hevc, {}, "hevc");
  testSeeks(hevc10Path, hevc10, {}, "hevc 10 bit");
  testSeeks(av1Path, av1, {}, "av1");
  testSeeks(fragmentedPath, fragmented, {}, "fragmented");

  const auto gpus = hw::adapters();
  for (const hw::Adapter& gpu : gpus) {
    std::string error;
    const ff::BufferRef device = hw::createDevice(gpu, error);
    if (!device) {
      std::printf("%s: %s\n", gpu.name.c_str(), error.c_str());
      continue;
    }
    testSeeks(bigPath, big, device, gpu.name.c_str());
    testSeeks(hevcPath, hevc, device, gpu.name.c_str());
    testSeeks(hevc10Path, hevc10, device, gpu.name.c_str());
    testSeeks(av1Path, av1, device, gpu.name.c_str());
    break;
  }

  // Playing on inside one group of pictures never touches the demuxer.
  VideoReader reader;
  std::string error;
  CHECK(reader.open(utf8(plain), {}, error));
  CHECK_EQ(numberAt(reader, 5 / 60.0), 5);
  const uint64_t seeks = reader.demuxerSeeks();
  CHECK_EQ(numberAt(reader, 20 / 60.0), 20);
  CHECK_EQ(numberAt(reader, 55 / 60.0), 55);
  CHECK_EQ(reader.demuxerSeeks(), seeks);
}

void testProbe(const shardtest::TempDir& dir)
{
  fixture::Options options;
  options.frames = 120;
  options.dropped = {30, 31};
  options.audio = {{"Playback Mix", 440, 0.25, 0}, {"Microphone", 880, 0.25, 0, 1, 44100}, {"", 220}};
  const auto path = makeClip(dir, "Source clip \xc3\xbc with spaces.mp4", options);
  MediaInfo info;
  std::string error;
  CHECK(probe(utf8(path), info, error));
  CHECK(std::abs(info.durationSec - 2) < 0.1);
  CHECK(info.sizeBytes == static_cast<int64_t>(std::filesystem::file_size(path)));
  CHECK(info.video.has_value());
  CHECK_EQ(info.video->codec, std::string("h264"));
  CHECK_EQ(info.video->width, 320);
  CHECK(std::abs(info.video->fps - 60) < 0.01); // dropped frames do not lower it
  CHECK_EQ(info.audio.size(), size_t(3));
  CHECK_EQ(info.audio[0].name, std::string("Playback Mix"));
  CHECK_EQ(info.audio[1].name, std::string("Microphone"));
  CHECK_EQ(info.audio[1].channels, 1);
  CHECK_EQ(info.audio[1].sampleRate, 44100);
  CHECK_EQ(info.audio[2].name, std::string(""));
  CHECK_EQ(info.audio[2].streamIndex, 3);

  CHECK(!probe(utf8(dir.path / "missing.mp4"), info, error));
  CHECK(!error.empty());
  shardtest::writeFile(dir.path / "broken.mp4", "this is not a video");
  CHECK(!probe(utf8(dir.path / "broken.mp4"), info, error));
}

void testStills(const shardtest::TempDir& dir)
{
  fixture::Options options;
  options.width = 640;
  options.height = 360;
  options.frames = 600;
  options.gop = 120;
  const auto path = utf8(makeClip(dir, "stills.mp4", options));
  Image image;
  std::string error;
  CHECK(extractFrame(path, 77 / 60.0, 320, 320, image, error));
  CHECK_EQ(image.width, 320);
  CHECK_EQ(image.height, 180);
  CHECK_EQ(fixture::frameNumber(image), 77);
  // Never enlarged, and times past the end show the last picture.
  CHECK(extractFrame(path, 999, 4000, 4000, image, error));
  CHECK_EQ(image.width, 640);
  CHECK_EQ(fixture::frameNumber(image), 599);

  // A filmstrip: every cell shows something from its own stretch.
  std::vector<double> times;
  for (int i = 0; i < 24; i++)
    times.push_back(i * 10.0 / 24);
  std::vector<int> numbers(times.size(), -1);
  CHECK(extractFrames(path, times, 160, 90,
                      [&](size_t index, Image&& cell) { numbers[index] = fixture::frameNumber(cell); }, error));
  for (size_t i = 0; i < times.size(); i++)
    CHECK(std::abs(numbers[i] / 60.0 - times[i]) < 0.5 * 10 / 24);
  for (size_t i = 1; i < times.size(); i++)
    CHECK(numbers[i] > numbers[i - 1]);

  int delivered = 0;
  CHECK(!extractFrames(path, times, 160, 90, [&](size_t, Image&&) { delivered++; }, error,
                       [&] { return delivered >= 3; }));
  CHECK(delivered <= 3);
  CHECK(!extractFrame(utf8(dir.path / "missing.mp4"), 0, 160, 90, image, error));

  // JPEG round trip with a path the C runtime cannot spell in ANSI.
  CHECK(extractFrame(path, 1, 320, 180, image, error));
  const auto jpeg = dir.path / std::filesystem::path(u8"thumbs \u03a9") / "frame.jpg";
  CHECK(writeJpeg(image, utf8(jpeg), 90, error));
  Image restored;
  CHECK(readImage(utf8(jpeg), restored, error));
  CHECK_EQ(restored.width, 320);
  CHECK_EQ(restored.height, 180);
  CHECK_EQ(fixture::frameNumber(restored), 60);
  CHECK(std::abs(fixture::meanLuma(restored) - fixture::meanLuma(image)) < 1.5);
  double difference = 0;
  for (size_t i = 0; i < image.bgra.size(); i++)
    difference += std::abs(image.bgra[i] - restored.bgra[i]);
  CHECK(difference / static_cast<double>(image.bgra.size()) < 4);
  int files = 0;
  for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(jpeg.parent_path()))
    files++;
  CHECK_EQ(files, 1); // no temporary left
  CHECK(std::filesystem::file_size(jpeg) > 1000);
  CHECK(!readImage(utf8(dir.path / "broken.mp4"), restored, error));
}

void testAudio(const shardtest::TempDir& dir)
{
  fixture::Options options;
  options.frames = 240;
  options.audio = {{"A", 440, 0.5, 0.25}, {"B", 1000, 0.25, 0}, {"C", 600, 0.5, 0, 1, 44100}};
  const auto path = utf8(makeClip(dir, "audio.mp4", options));
  std::string error;

  std::vector<float> peaks;
  CHECK(extractWaveform(path, 1, 400, peaks, error));
  CHECK_EQ(peaks.size(), size_t(400));
  const double bucketSec = 4.0 / 400;
  int wrong = 0;
  for (size_t i = 0; i < 396; i++) {
    const double inSecond = std::fmod((static_cast<double>(i) + 0.5) * bucketSec, 1.0);
    if (inSecond > 0.02 && inSecond < 0.22 && std::abs(peaks[i] - 0.5) > 0.06)
      wrong++;
    if (inSecond > 0.29 && inSecond < 0.97 && peaks[i] > 0.03)
      wrong++;
  }
  CHECK_EQ(wrong, 0);
  CHECK(extractWaveform(path, 2, 50, peaks, error));
  for (size_t i = 1; i < 49; i++)
    CHECK(std::abs(peaks[i] - 0.25) < 0.04);
  CHECK(!extractWaveform(path, 0, 50, peaks, error)); // the video stream
  CHECK(!extractWaveform(path, 9, 50, peaks, error));
  CHECK(!extractWaveform(path, 1, 50, peaks, error, [] { return true; }));

  // Mixing: volumes, mute, gaps and cuts at sample positions.
  AudioTrackPlan beeps, tone, mono;
  beeps.streamIndex = 1;
  beeps.segments = {{0.5, 1, 2}, {2, 3, 3.5}};
  tone.streamIndex = 2;
  tone.volume = 2;
  tone.segments = {{0, 0, 1}};
  mono.streamIndex = 3;
  mono.segments = {{3, 0, 1}};
  AudioMixer mixer;
  CHECK(mixer.open(path, {beeps, tone, mono}, error));
  CHECK_EQ(mixer.trackCount(), size_t(3));
  std::vector<float> mix(static_cast<size_t>(5 * kAudioRate) * 2);
  const auto render = [&](int block) {
    for (int64_t at = 0; at < 5 * kAudioRate; at += block)
      mixer.mix(at, static_cast<int>(std::min<int64_t>(block, 5 * kAudioRate - at)), mix.data() + at * 2);
  };
  render(1000);
  CHECK(std::abs(fixture::toneLevel(mix, 1000, 0.1, 0.4) - 0.5) < 0.03);
  CHECK(fixture::toneLevel(mix, 1000, 1.05, 1.4) < 0.01);
  CHECK(std::abs(fixture::toneLevel(mix, 440, 0.52, 0.72) - 0.5) < 0.04);
  CHECK(fixture::rms(mix, 1.1, 1.95) < 0.003);
  CHECK(std::abs(fixture::toneLevel(mix, 440, 2.02, 2.22) - 0.5) < 0.04);
  // Mono is spread to both sides 3 dB down, like FFmpeg's default downmix rule.
  CHECK(std::abs(fixture::toneLevel(mix, 600, 3.1, 3.9) - 0.5 * 0.7071) < 0.03);
  CHECK(fixture::rms(mix, 4.1, 5) < 0.001);
  // The beep starts at its sample: energy right after, nothing right before.
  CHECK(fixture::rms(mix, 1.6, 1.99) < 0.003);
  CHECK(fixture::rms(mix, 2.003, 2.02) > 0.2);

  const std::vector<float> first = mix;
  render(333); // the block size does not change the result
  double worst = 0;
  for (size_t i = 0; i < mix.size(); i++)
    worst = std::max(worst, static_cast<double>(std::abs(mix[i] - first[i])));
  // AAC noise substitution keeps its random state across the seek back.
  CHECK(worst < 5e-3);

  beeps.muted = true;
  tone.volume = 1;
  mixer.setGains({beeps, tone, mono});
  render(1000);
  CHECK(fixture::toneLevel(mix, 440, 2.02, 2.22) < 0.01);
  CHECK(std::abs(fixture::toneLevel(mix, 1000, 0.1, 0.4) - 0.25) < 0.02);

  // Filters: the limiter keeps the length, atempo changes it.
  AudioFilter limiter;
  CHECK(limiter.open(mixLimiter(2), error));
  std::vector<float> loud(static_cast<size_t>(kAudioRate) * 2), limited;
  for (size_t i = 0; i < loud.size(); i++)
    loud[i] = static_cast<float>(1.6 * std::sin(2 * 3.14159265 * 300 * static_cast<double>(i / 2) / kAudioRate));
  for (size_t at = 0; at < loud.size(); at += 2048)
    CHECK(limiter.push(loud.data() + at, static_cast<int>(std::min<size_t>(2048, loud.size() - at) / 2)));
  CHECK(limiter.finish());
  CHECK(limiter.pull(limited));
  CHECK(std::abs(static_cast<double>(limited.size()) - static_cast<double>(loud.size())) < 600);
  float loudest = 0;
  for (const float value : limited)
    loudest = std::max(loudest, std::abs(value));
  CHECK(loudest <= 1.001f);
  CHECK(std::string(mixLimiter(1)).empty());
}

void testSpeed(const shardtest::TempDir& dir)
{
  fixture::Options options;
  options.width = 1920;
  options.height = 1080;
  options.frames = 1200;
  options.gop = 120;
  options.audio = {{"A", 440, 0.5, 0.25}};
  const auto path = utf8(makeClip(dir, "speed.mp4", options));
  std::string error;
  MediaInfo info;
  auto start = Clock::now();
  CHECK(probe(path, info, error));
  std::printf("probe 1080p60: %.1f ms\n", milliseconds(start));
  Image image;
  start = Clock::now();
  CHECK(extractFrame(path, 1.9, 320, 320, image, error));
  std::printf("exact still at frame 114 of a 120 frame GOP: %.1f ms\n", milliseconds(start));
  std::vector<double> times;
  for (int i = 0; i < 12; i++)
    times.push_back(i * 20.0 / 12);
  start = Clock::now();
  CHECK(extractFrames(path, times, 160, 90, [](size_t, Image&&) {}, error));
  std::printf("12 cell filmstrip of 20 s: %.1f ms\n", milliseconds(start));
  times.clear();
  for (int i = 0; i < 48; i++)
    times.push_back(i * 20.0 / 48);
  start = Clock::now();
  CHECK(extractFrames(path, times, 160, 90, [](size_t, Image&&) {}, error));
  std::printf("48 cell filmstrip of 20 s: %.1f ms\n", milliseconds(start));
  std::vector<float> peaks;
  start = Clock::now();
  CHECK(extractWaveform(path, 1, 2400, peaks, error));
  std::printf("waveform of 20 s: %.1f ms\n", milliseconds(start));
}

} // namespace

int main(int argc, char** argv)
{
  setLogSink([](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); });
  shardtest::TempDir dir;
  if (argc > 1 && std::strcmp(argv[1], "--speed") == 0) {
    testSpeed(dir);
  } else {
    testProbe(dir);
    testReader(dir);
    testStills(dir);
    testAudio(dir);
  }

  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
