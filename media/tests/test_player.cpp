// Playback on generated clips: which picture is on screen at which time, and
// what is heard then. The audio device is simulated, so nothing is audible and
// the sound can be compared with the pictures.
#include "audio_mixer.h"
#include "fixture.h"
#include "hw_device.h"
#include "player_impl.h"
#include "shard/media/log.h"
#include "test_util.h"
#include "wait_timer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

#ifdef _WIN32
#include <d3d11.h>
#include <wrl/client.h>
#else
#include <ctime>
#endif

using namespace shard::media;
using fixture::utf8;

namespace {

// Precise, unlike the scheduler's 15 ms steps on Windows.
void sleepMs(double milliseconds)
{
  thread_local const std::unique_ptr<WaitTimer> timer = WaitTimer::create();
  timer->wait(nowUs() + static_cast<int64_t>(milliseconds * 1000));
}

// CPU time of the whole process.
double cpuMs()
{
#ifdef _WIN32
  FILETIME created, exited, kernel, user;
  GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
  const auto value = [](const FILETIME& time) {
    return static_cast<double>((static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime) / 10000;
  };
  return value(kernel) + value(user);
#else
  return static_cast<double>(std::clock()) * 1000 / CLOCKS_PER_SEC;
#endif
}

// What a sound card does: asks for 10 ms at a time and plays it a little later.
struct Device {
  static constexpr int64_t kLatencyFrames = 960;

  std::mutex mutex;
  std::vector<float> sound; // everything rendered since the last start
  int64_t startedUs = 0;
  int starts = 0;
  bool running = false;
  bool refuse = false;

  std::atomic<bool> loseNow{false};

  std::vector<float> recording()
  {
    std::lock_guard lock(mutex);
    return sound;
  }
};

class FakeOutput final : public AudioOutput {
public:
  FakeOutput(std::shared_ptr<Device> device, AudioOutputEvents events)
      : device_(std::move(device)), events_(std::move(events))
  {
  }
  ~FakeOutput() override { stop(); }
  bool start(std::string& error) override
  {
    if (thread_.joinable())
      thread_.join();
    if (device_->refuse) {
      error = "no device";
      return false;
    }
    {
      std::lock_guard lock(device_->mutex);
      device_->sound.clear();
      device_->startedUs = nowUs();
      device_->starts++;
      device_->running = true;
    }
    quit_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
  }
  void stop() override
  {
    quit_ = true;
    if (thread_.joinable())
      thread_.join();
    std::lock_guard lock(device_->mutex);
    device_->running = false;
  }

private:
  void run()
  {
    constexpr int kFrames = 480;
    std::vector<float> block(kFrames * 2);
    int64_t rendered = 0;
    const int64_t start = device_->startedUs;
    while (!quit_) {
      if (device_->loseNow.exchange(false)) {
        events_.lost();
        return;
      }
      const int64_t at = nowUs();
      const int64_t elapsed = (at - start) * 48 / 1000;
      while (rendered < elapsed + 2 * kFrames) {
        events_.render(block.data(), kFrames);
        rendered += kFrames;
        std::lock_guard lock(device_->mutex);
        device_->sound.insert(device_->sound.end(), block.begin(), block.end());
      }
      events_.clock(std::max<int64_t>(0, elapsed - Device::kLatencyFrames), at);
      sleepMs(8);
    }
  }

  std::shared_ptr<Device> device_;
  AudioOutputEvents events_;
  std::atomic<bool> quit_{false};
  std::thread thread_;
};

AudioOutputFactory outputOn(const std::shared_ptr<Device>& device)
{
  return [device](AudioOutputEvents events) { return std::make_unique<FakeOutput>(device, std::move(events)); };
}

std::filesystem::path makeClip(const shardtest::TempDir& dir, const char* name, const fixture::Options& options)
{
  const auto path = dir.path / name;
  std::string error;
  if (!fixture::writeClip(path, options, error)) {
    shardtest::reportFailure(__FILE__, __LINE__, std::string(name) + ": " + error);
    return {};
  }
  return path;
}

// -1: black. Frames keep their decoder picture in `hold`.
int numberOf(const VideoFrame& frame)
{
  return frame.blank || !frame.hold ? -1 : fixture::frameNumber(*static_cast<const AVFrame*>(frame.hold.get()));
}

template <class Condition>
bool waitFor(const Condition& condition, double timeoutMs = 5000)
{
  const int64_t until = nowUs() + static_cast<int64_t>(timeoutMs * 1000);
  while (!condition()) {
    if (nowUs() > until)
      return false;
    sleepMs(1);
  }
  return true;
}

bool waitReady(Player& player)
{
  return waitFor([&] { return player.state() != PlayerState::Loading; }, 10000) &&
         player.state() == PlayerState::Ready;
}

// Waits for the picture with this number; returns the last one seen otherwise.
int settle(Player& player, int expected, double timeoutMs = 3000)
{
  int number = -2;
  waitFor(
      [&] {
        VideoFrame frame;
        if (player.frame(frame))
          number = numberOf(frame);
        return number == expected;
      },
      timeoutMs);
  return number;
}

// A log of what was on screen.
struct Shown {
  int64_t atUs = 0;
  double position = 0;
  int number = 0;
  bool blank = false;
};

std::vector<Shown> watch(Player& player, double milliseconds, bool untilEnd = false)
{
  std::vector<Shown> log;
  const int64_t until = nowUs() + static_cast<int64_t>(milliseconds * 1000);
  uint64_t serial = 0;
  int number = -2;
  bool blank = false;
  while (nowUs() < until && !(untilEnd && !player.playing())) {
    VideoFrame frame;
    Shown shown;
    const bool any = player.frame(frame);
    shown.position = player.position();
    shown.atUs = nowUs();
    if (any && frame.serial != serial) {
      serial = frame.serial;
      number = numberOf(frame);
      blank = frame.blank;
    }
    shown.number = number;
    shown.blank = blank;
    log.push_back(shown);
    sleepMs(2);
  }
  return log;
}

TimelinePlan planOf(const MediaInfo& info, std::vector<Segment> video)
{
  TimelinePlan plan = TimelinePlan::wholeFile(info);
  plan.video = video;
  for (AudioTrackPlan& track : plan.audio)
    track.segments = video;
  return plan;
}

// The picture number a plan shows at a timeline second; -1 in a gap.
int expectedAt(const std::vector<Segment>& video, double at, double fps)
{
  for (const Segment& segment : video) {
    if (at >= segment.timelineStart - 1e-6 && at < segment.timelineStart + segment.sourceEnd - segment.sourceStart)
      return std::min(static_cast<int>(std::floor((segment.sourceStart + at - segment.timelineStart) * fps + 0.1)),
                      static_cast<int>(std::ceil(segment.sourceEnd * fps - 1e-6)) - 1);
  }
  return -1;
}

void testSeeking(const shardtest::TempDir& dir, const GpuContext& gpu, bool hardware, const char* what)
{
  fixture::Options options;
  options.width = 1280;
  options.height = 720;
  options.frames = 480;
  options.gop = 120;
  options.dropped = {200, 201, 202, 203};
  const auto path = makeClip(dir, (std::string("seek-") + what + ".mp4").c_str(), options);
  auto player = createPlayer(gpu, nullptr);
  std::atomic<int> wakes{0};
  player->setWake([&] { wakes++; });
  CHECK(player->state() == PlayerState::Empty);
  player->open(utf8(path));
  CHECK(waitReady(*player));
  CHECK_EQ(settle(*player, 0), 0);
  CHECK(wakes > 0);
  CHECK_EQ(player->stats().hardware, hardware);
  std::printf("%s: %s\n", what, player->stats().decoder.c_str());
  VideoFrame frame;
  CHECK(player->frame(frame));
  CHECK_EQ(frame.width, 1280);
  CHECK(frame.format == FrameFormat::Nv12);
  CHECK((frame.texture != nullptr) == hardware);
  CHECK((frame.planes[0] != nullptr) == !hardware);
  const uint64_t serial = frame.serial;
  CHECK(player->frame(frame));
  CHECK_EQ(frame.serial, serial); // the same picture keeps its serial

  for (const int number : {300, 10, 11, 14, 9, 130, 119, 479, 0, 250}) {
    player->seek(number / 60.0);
    CHECK_EQ(settle(*player, number), number);
    CHECK(std::abs(player->position() - number / 60.0) < 1e-6);
  }
  player->seek(201.5 / 60); // inside dropped frames the last picture stays
  CHECK_EQ(settle(*player, 199), 199);

  // Single steps in both directions, across a group of pictures and a hole.
  player->seek(236 / 60.0);
  CHECK_EQ(settle(*player, 236), 236);
  for (int number = 237; number <= 250; number++) {
    player->step(1);
    CHECK_EQ(settle(*player, number), number);
  }
  for (int number = 249; number >= 204; number--) {
    player->step(-1);
    CHECK_EQ(settle(*player, number), number);
    CHECK(std::abs(player->position() - number / 60.0) < 1e-6);
  }
  player->step(-1);
  CHECK_EQ(settle(*player, 199), 199);
  player->step(1);
  CHECK_EQ(settle(*player, 204), 204);
  // Held down, steps add up.
  for (int i = 0; i < 20; i++)
    player->step(1);
  CHECK_EQ(settle(*player, 224), 224);
  for (int i = 0; i < 12; i++)
    player->step(-1);
  CHECK_EQ(settle(*player, 212), 212);
  // Not beyond the ends.
  player->seek(0);
  player->step(-1);
  CHECK_EQ(settle(*player, 0), 0);
  player->seek(8);
  CHECK_EQ(settle(*player, 479), 479);
  CHECK(player->ended());
  player->step(1);
  CHECK_EQ(settle(*player, 479, 100), 479);
  player->step(-1);
  CHECK_EQ(settle(*player, 478), 478);
  CHECK(!player->ended());

  // Scrubbing: something new is shown all the time, the last target exactly.
  std::mt19937 random(7);
  for (const bool backwards : {false, true}) {
    std::set<uint64_t> serials;
    const int64_t start = nowUs();
    int target = 0;
    for (int i = 0; i < 100; i++) {
      target = backwards ? 470 - i * 4 : static_cast<int>(random() % 190);
      player->seek(target / 60.0);
      sleepMs(8);
      if (player->frame(frame))
        serials.insert(frame.serial);
    }
    const double elapsed = static_cast<double>(nowUs() - start) / 1000;
    if (target >= 200 && target <= 203)
      target = 199;
    CHECK_EQ(settle(*player, target), target);
    std::printf("%s: %zu pictures while scrubbing %s for %.0f ms\n", what, serials.size(),
                backwards ? "backwards" : "randomly", elapsed);
    CHECK(static_cast<double>(serials.size()) > elapsed / 150);
  }

  // Asleep while paused: no wakeups, no CPU time.
  sleepMs(300);
  const int before = wakes;
  const double cpu = cpuMs();
  sleepMs(500);
  CHECK_EQ(wakes.load(), before);
  CHECK(cpuMs() - cpu < 16);

  player->close();
  CHECK(player->state() == PlayerState::Empty);
  CHECK(!player->frame(frame));
  // Reopening right away, and closing while still loading.
  player->open(utf8(path));
  player->seek(1);
  player->close();
  player->open(utf8(path));
  player->seek(2);
  CHECK(waitReady(*player));
  CHECK_EQ(settle(*player, 120), 120);
  player->open(utf8(dir.path / "missing.mp4"));
  CHECK(!waitReady(*player));
  CHECK(!player->error().empty());
}

void testPlayback(const shardtest::TempDir& dir, const GpuContext& gpu, const char* what)
{
  fixture::Options options;
  options.width = 1280;
  options.height = 720;
  options.frames = 360;
  options.gop = 90;
  options.audio = {{"Mix", 440, 0.5, 0.1}, {"Voice", 1000, 0.25, 0}};
  const auto path = utf8(makeClip(dir, (std::string("play-") + what + ".mp4").c_str(), options));
  const auto device = std::make_shared<Device>();
  auto player = createPlayer(gpu, outputOn(device));
  player->open(path);
  CHECK(waitReady(*player));
  CHECK_EQ(settle(*player, 0), 0);
  const MediaInfo info = player->info();
  CHECK_EQ(info.audio.size(), size_t(2));

  // Cuts, a jump back, and a gap.
  const std::vector<Segment> cuts{{0, 1, 1.6}, {0.6, 4, 4.5}, {1.1, 0.5, 1.2}, {2, 3, 3.5}};
  player->setPlan(planOf(info, cuts));
  CHECK_EQ(settle(*player, 60), 60);
  player->play();
  CHECK(player->playing());
  auto log = watch(*player, 5000, true);
  CHECK(player->ended());
  CHECK(!player->playing());
  CHECK(std::abs(player->position() - 2.5) < 1e-6);
  int wrong = 0, late = 0, pictures = 0, black = 0;
  for (size_t i = 0; i < log.size(); i++) {
    if (i && log[i].number != log[i - 1].number)
      pictures++;
    black += log[i].blank;
    const int expected = expectedAt(cuts, log[i].position, 60);
    if (log[i].number == expected)
      continue;
    late++;
    // Off by the moment between two calls at most, also right behind a cut.
    if (log[i].number != expectedAt(cuts, log[i].position + 0.003, 60) &&
        log[i].number != expectedAt(cuts, log[i].position - 0.034, 60) &&
        log[i].number != expectedAt(cuts, log[i].position - 0.017, 60))
      wrong++;
  }
  std::printf("%s: %d pictures, %d of %zu looks off by one, %d wrong, %llu dropped\n", what, pictures, late,
              log.size(), wrong, static_cast<unsigned long long>(player->stats().framesDropped));
  CHECK_EQ(wrong, 0);
  CHECK(late < static_cast<int>(log.size()) / 10);
  CHECK(pictures > 120); // of 138
  CHECK(black > 50 && black < 130); // 0.2 s at 2 ms, give or take the sleeps
  CHECK(player->stats().framesPresented > 120);

  // Sound and picture: a beep starts with every full source second.
  player->setPlan(TimelinePlan::wholeFile(info));
  player->seek(0.5);
  player->play();
  log = watch(*player, 1900);
  player->pause();
  std::vector<float> heard = device->recording();
  const auto onset = [&](double fromSec) {
    for (size_t i = static_cast<size_t>(fromSec * kAudioRate) * 2; i < heard.size(); i += 2) {
      if (std::abs(heard[i]) > 0.1f)
        return static_cast<double>(i / 2) / kAudioRate;
    }
    return -1.0;
  };
  for (const double second : {1.0, 2.0}) {
    const double at = onset(second - 0.5 - 0.2);
    CHECK(std::abs(at - (second - 0.5)) < 0.005);
    // When that sample left the speaker, the second's first picture was up.
    const int64_t heardUs =
        device->startedUs + static_cast<int64_t>((at * kAudioRate + Device::kLatencyFrames) * 1000 / 48);
    const auto look = std::min_element(log.begin(), log.end(), [&](const Shown& a, const Shown& b) {
      return std::llabs(a.atUs - heardUs) < std::llabs(b.atUs - heardUs);
    });
    std::printf("%s: beep %.0f heard at position %.4f with picture %d\n", what, second, look->position, look->number);
    CHECK(std::abs(look->position - second) < 0.012);
    CHECK(std::abs(look->number - second * 60) <= 1);
  }
  CHECK(player->position() > 2.2 && player->position() < 2.5);
  const double paused = player->position();
  sleepMs(50);
  CHECK_EQ(player->position(), paused);
  {
    std::lock_guard lock(device->mutex);
    CHECK(!device->running);
  }

  // Speed: the timeline runs faster or slower, the tone stays the same.
  TimelinePlan voice = TimelinePlan::wholeFile(info);
  voice.audio[0].included = false;
  voice.audio[1].included = true;
  player->setPlan(voice);
  for (const double rate : {0.25, 0.5, 1.5, 2.0}) {
    player->seek(0.2);
    player->setRate(rate);
    player->play();
    log = watch(*player, 900);
    player->pause();
    const auto& first = log[log.size() / 4];
    const double measured =
        (log.back().position - first.position) / (static_cast<double>(log.back().atUs - first.atUs) * 1e-6);
    heard = device->recording();
    const double tone = fixture::toneLevel(heard, 1000, 0.2, 0.7);
    std::printf("%s: rate %.2f measured %.3f, tone %.3f\n", what, rate, measured, tone);
    CHECK(std::abs(measured - rate) < rate * 0.03);
    CHECK(tone > 0.15);
    CHECK(fixture::toneLevel(heard, 1000 * rate, 0.2, 0.7) < 0.06);
  }
  player->setRate(1);

  // Volumes change while playing, without a restart.
  player->seek(0);
  player->play();
  CHECK(waitFor([&] { return player->position() > 0.3; }));
  const int starts = device->starts;
  voice.audio[1].volume = 2;
  player->setPlan(voice);
  sleepMs(450);
  voice.audio[1].muted = true;
  player->setPlan(voice);
  sleepMs(400);
  player->pause();
  CHECK_EQ(device->starts, starts);
  heard = device->recording();
  CHECK(std::abs(fixture::toneLevel(heard, 1000, 0.1, 0.3) - 0.25) < 0.02);
  CHECK(std::abs(fixture::toneLevel(heard, 1000, 0.6, 0.75) - 0.5) < 0.03);
  const double total = static_cast<double>(heard.size() / 2) / kAudioRate;
  CHECK(fixture::rms(heard, total - 0.1, total - 0.02) < 0.001);
  voice.audio[1].muted = false;
  player->setPlan(voice);
  player->setVolume(0.5);
  player->seek(0);
  player->play();
  sleepMs(400);
  player->setMuted(true);
  // Counted in what was played: a sleep takes longer on a busy PC.
  const double muted = static_cast<double>(device->recording().size() / 2) / kAudioRate;
  sleepMs(200);
  player->pause();
  heard = device->recording();
  CHECK(std::abs(fixture::toneLevel(heard, 1000, 0.1, 0.3) - 0.25) < 0.02); // 2 x 0.5 x 0.25
  const double ended = static_cast<double>(heard.size() / 2) / kAudioRate;
  CHECK(ended > muted + 0.15);
  CHECK(fixture::rms(heard, muted + 0.1, ended - 0.02) < 0.001);
  player->setMuted(false);
  player->setVolume(1);

  // Looping goes round without stopping; switched off, the pass ends.
  const std::vector<Segment> loop{{0, 2, 2.4}};
  player->setPlan(planOf(info, loop));
  player->setLoop(true);
  player->seek(0.2);
  CHECK_EQ(settle(*player, 132), 132);
  player->play();
  const int64_t looping = nowUs();
  log = watch(*player, 1500);
  const double rounds = (0.2 + static_cast<double>(nowUs() - looping) / 1e6) / 0.4;
  wrong = 0;
  int wraps = 0;
  for (size_t i = 1; i < log.size(); i++) {
    wraps += log[i].position < log[i - 1].position - 0.2;
    const int expected = expectedAt(loop, log[i].position, 60);
    const int offset = std::abs(log[i].number - expected);
    if (offset > 1 && offset < 22)
      wrong++;
  }
  CHECK(std::abs(wraps - std::floor(rounds)) <= 1);
  CHECK_EQ(wrong, 0);
  CHECK(player->playing());
  player->setLoop(false);
  CHECK(waitFor([&] { return player->ended(); }, 800));
  CHECK_EQ(settle(*player, 143), 143);
  CHECK(std::abs(player->position() - 0.4) < 1e-6);
  player->play(); // starts over
  CHECK(player->position() < 0.1);
  CHECK(waitFor([&] { return player->ended(); }, 1500));

  // The plan changes under the playhead: position and play state stay.
  player->setPlan(TimelinePlan::wholeFile(info));
  player->seek(3);
  player->play();
  CHECK(waitFor([&] { return player->position() > 3.2; }));
  player->setPlan(planOf(info, {{0, 0, 2}, {2, 4, 6}}));
  CHECK(player->playing());
  CHECK(player->position() > 3.2 && player->position() < 3.4);
  CHECK(waitFor([&] { return player->position() > 3.5; }));
  VideoFrame frame;
  CHECK(player->frame(frame));
  CHECK(std::abs(numberOf(frame) / 60.0 - (player->position() + 2)) < 0.05);

  // The device disappears while playing: playback moves on to the next one.
  const int startsBefore = device->starts;
  const double lostAt = player->position();
  device->loseNow = true;
  CHECK(waitFor([&] { return device->starts > startsBefore; }, 1000));
  CHECK(waitFor([&] { return player->position() > lostAt + 0.1; }, 1000));
  player->pause();
  // No device at all: pictures go on by the system clock.
  device->refuse = true;
  player->seek(1);
  player->play();
  const int64_t startUs = nowUs();
  CHECK(waitFor([&] { return player->position() > 1.3; }, 1000));
  CHECK(nowUs() - startUs > 250'000);
  player->pause();

  // An invalid edit is ignored, an empty one shows nothing.
  const double position = player->position();
  player->setPlan(planOf(info, {{0, 5, 900}}));
  CHECK_EQ(player->position(), position);
  player->setPlan({});
  CHECK(waitFor([&] { return player->frame(frame) && frame.blank; }));
  CHECK_EQ(player->position(), 0.0);
  player->play();
  CHECK(!player->playing());
}

void testAudioOnly(const shardtest::TempDir& dir)
{
  // Pictures only for half of the sound.
  fixture::Options options;
  options.frames = 60;
  options.audio = {{"A", 440, 0.5, 0.1}};
  const auto path = utf8(makeClip(dir, "short.mp4", options));
  const auto device = std::make_shared<Device>();
  auto player = createPlayer({}, outputOn(device));
  player->open(path);
  player->play(); // while loading
  CHECK(waitReady(*player));
  CHECK(player->playing());
  CHECK(waitFor([&] { return player->position() > 0.3; }));
  TimelinePlan plan = TimelinePlan::wholeFile(player->info());
  plan.video.clear();
  player->pause();
  player->setPlan(plan);
  player->seek(0.5);
  VideoFrame frame;
  CHECK(waitFor([&] { return player->frame(frame) && frame.blank; }));
  player->play();
  CHECK(waitFor([&] { return player->ended(); }, 2000));
}

#ifdef _WIN32
Microsoft::WRL::ComPtr<ID3D11Device> createD3dDevice(D3D_DRIVER_TYPE type)
{
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  const UINT flags =
      D3D11_CREATE_DEVICE_BGRA_SUPPORT | (type == D3D_DRIVER_TYPE_HARDWARE ? D3D11_CREATE_DEVICE_VIDEO_SUPPORT : 0);
  D3D11CreateDevice(nullptr, type, nullptr, flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr,
                    nullptr);
  return device;
}
#endif

void testRealDevice(const shardtest::TempDir& dir)
{
  // The system's audio device, muted.
  fixture::Options options;
  options.frames = 240;
  options.audio = {{"A", 440, 0.1, 0.1}};
  const auto path = utf8(makeClip(dir, "real.mp4", options));
  auto player = Player::create({});
  player->setMuted(true);
  player->open(path);
  CHECK(waitReady(*player));
  player->play();
  const int64_t pressedUs = nowUs();
  CHECK(waitFor([&] { return player->position() > 0.01; }, 3000));
  std::printf("system audio device: sound %.0f ms after play, %.0f ms buffered\n",
              static_cast<double>(nowUs() - pressedUs) / 1000, player->stats().audioBufferedMs);
  sleepMs(300);
  // Virtual devices can jump ahead by some ten milliseconds every few seconds.
  // A mistake of the player would show every time.
  double speed = 0;
  for (int i = 0; i < 3 && std::abs(speed - 1) >= 0.01; ++i) {
    const double from = player->position();
    const int64_t fromUs = nowUs();
    sleepMs(800);
    speed = (player->position() - from) / (static_cast<double>(nowUs() - fromUs) * 1e-6);
    std::printf("system audio device: clock runs at %.4f\n", speed);
  }
  CHECK(std::abs(speed - 1) < 0.01);
  player->pause();
  player->play();
  const int64_t againUs = nowUs();
  const double paused = player->position();
  CHECK(waitFor([&] { return player->position() > paused + 0.005; }, 3000));
  std::printf("system audio device: %.0f ms after the second play\n", static_cast<double>(nowUs() - againUs) / 1000);
}

double percentile(std::vector<double> values, double share)
{
  std::sort(values.begin(), values.end());
  return values.empty() ? 0 : values[static_cast<size_t>(share * static_cast<double>(values.size() - 1))];
}

// Seek latency and CPU time, for docs and tuning. Not part of the test run.
void measure(const shardtest::TempDir& dir, const GpuContext& gpu, const char* what)
{
  struct Size {
    int width, height, bitrate;
  };
  for (const Size size : {Size{1920, 1080, 16000}, Size{2560, 1440, 30000}}) {
    fixture::Options options;
    options.encoder = "h264_nvenc";
    options.width = size.width;
    options.height = size.height;
    options.frames = 1200;
    options.gop = 120;
    options.bitrateKbps = size.bitrate;
    options.noise = true;
    options.audio = {{"A", 440, 0.1, 0.1}};
    const auto path = dir.path / (std::to_string(size.height) + ".mp4");
    std::string error;
    if (!std::filesystem::exists(path) && !fixture::writeClip(path, options, error)) {
      std::printf("%s\n", error.c_str());
      return;
    }
    const auto device = std::make_shared<Device>();
    auto player = createPlayer(gpu, outputOn(device));
    player->open(utf8(path));
    CHECK(waitReady(*player));
    settle(*player, 0);
    std::mt19937 random(3);
    std::vector<double> latencies;
    for (int i = 0; i < 100; i++) {
      const int target = static_cast<int>(random() % 1200);
      player->seek(target / 60.0);
      const int64_t start = nowUs();
      VideoFrame frame;
      waitFor([&] { return player->frame(frame) && std::abs(frame.timelineSec - target / 60.0) < 0.001; });
      latencies.push_back(static_cast<double>(nowUs() - start) / 1000);
      sleepMs(60);
    }
    player->seek(0);
    settle(*player, 0);
    player->play();
    sleepMs(500);
    const double cpu = cpuMs();
    const int64_t start = nowUs();
    const uint64_t presented = player->stats().framesPresented;
    while (nowUs() - start < 8'000'000) {
      VideoFrame frame;
      player->frame(frame);
      sleepMs(16);
    }
    const double elapsed = static_cast<double>(nowUs() - start) / 1000;
    const PlaybackStats stats = player->stats();
    std::printf("%s %dx%d: seek p50 %.1f ms, p95 %.1f ms; playback %.1f %% of one core, %llu shown, %llu dropped\n",
                what, size.width, size.height, percentile(latencies, 0.5), percentile(latencies, 0.95),
                (cpuMs() - cpu) / elapsed * 100, static_cast<unsigned long long>(stats.framesPresented - presented),
                static_cast<unsigned long long>(stats.framesDropped));
  }
}

} // namespace

int main(int argc, char** argv)
{
  setLogSink([](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); });
  shardtest::TempDir dir;
  const bool speed = argc > 1 && std::strcmp(argv[1], "--speed") == 0;
  GpuContext gpu;
#ifdef _WIN32
  const auto hardware = createD3dDevice(D3D_DRIVER_TYPE_HARDWARE);
  gpu.d3d11Device = hardware.Get();
#endif
  std::string error;
  const bool decodes = gpu.d3d11Device && hw::wrapDevice(gpu, error);
  if (argc > 1 && std::strcmp(argv[1], "--device") == 0) {
    testRealDevice(dir);
  } else if (speed) {
    if (decodes)
      measure(dir, gpu, "hardware");
    measure(dir, {}, "software");
  } else {
    testSeeking(dir, {}, false, "software");
    testPlayback(dir, {}, "software");
    testAudioOnly(dir);
    if (decodes) {
      testSeeking(dir, gpu, true, "hardware");
      testPlayback(dir, gpu, "hardware");
    } else {
      std::printf("no hardware decoding here: %s\n", error.c_str());
    }
#ifdef _WIN32
    // A renderer on the software rasterizer cannot decode, so pictures come
    // through system memory.
    if (const auto warp = createD3dDevice(D3D_DRIVER_TYPE_WARP)) {
      GpuContext software;
      software.d3d11Device = warp.Get();
      testSeeking(dir, software, false, "warp");
    }
#endif
    auto probe = createAudioOutput({[](float*, int) {}, [](int64_t, int64_t) {}, [] {}});
    if (probe && probe->start(error)) {
      probe->stop();
      probe.reset();
      testRealDevice(dir);
    } else {
      std::printf("no audio device here\n");
    }
  }
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
