// End-to-end tests of shardcore: a real core captures the programs started
// here, and the files it saves are decoded and measured.
//
//   shard_scenario_tests <scenario> <shardcore.exe> <folder with the test programs>
//
// Exit code 77: no hardware encoder or a missing permission, nothing tested.
// SHARD_KEEP_SCENARIO=1 keeps the folder with the files and the core's log,
// SHARD_SCENARIO_SAVES=<n> changes how many clips "saves" makes.
#include "core_process.h"
#include "media_file.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>

#include <powrprof.h>

using namespace scenario;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr UINT kResize = WM_APP + 1; // scenario_game.cpp
constexpr const char* kGame = "shard_scenario_game.exe";

fs::path g_core, g_programs;

void check(bool ok, const std::string& what)
{
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok)
    fail(what);
}

template <class... T> std::string format(const char* pattern, T... values)
{
  char text[512];
  std::snprintf(text, sizeof text, pattern, values...);
  return text;
}

void pause(double seconds) { Sleep(static_cast<DWORD>(seconds * 1000)); }

// The test game and its window.
struct Game {
  Child process;
  HWND window = nullptr;

  explicit Game(const std::wstring& arguments = L"1280 720", const char* exe = kGame)
  {
    static int count = 0;
    const std::wstring title = L"Shard scenario " + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++count);
    process = Child(g_programs / exe, L"\"" + title + L"\" " + arguments);
    for (int i = 0; i < 1000 && !window; ++i) {
      if (const auto code = process.waitExit(10)) {
        if (*code == 77)
          ExitProcess(77);
        fail("the test game ended with code " + std::to_string(*code));
      }
      window = FindWindowW(L"ShardScenarioGame", title.c_str());
    }
    if (!window)
      fail("the test game has no window");
    // Window tools (snap zones and the like) may put a new window where the
    // last one of this program was once it shows; the scenarios need the size
    // they asked for.
    int width = 0;
    int height = 0;
    if (swscanf_s(arguments.c_str(), L"%d %d", &width, &height) != 2)
      return;
    for (int i = 0; i < 300 && !IsWindowVisible(window); ++i)
      Sleep(10);
    Sleep(300);
    int kept = 0;
    for (int i = 0; i < 300 && kept < 5; ++i) {
      RECT client = {};
      GetClientRect(window, &client);
      kept = client.right == width && client.bottom == height ? kept + 1 : 0;
      if (!kept && i % 25 == 0)
        resize(width, height);
      Sleep(20);
    }
    if (kept < 5)
      fail("the test game window does not keep its size");
  }
  void resize(int width, int height) const { PostMessageW(window, kResize, static_cast<WPARAM>(width), height); }
  void minimize() const { ShowWindow(window, SW_SHOWMINNOACTIVE); }
  void restore() const { ShowWindow(window, SW_SHOWNOACTIVATE); }
  int soundUnevenMs() const { return static_cast<int>(reinterpret_cast<INT_PTR>(GetPropW(window, L"SoundUnevenMs"))); }
};

json gameConfig(const json& video = {{"preset", "medium"}, {"fps", 60}})
{
  return {{"capture", {{"mode", "game"}, {"monitor", 0}}},
          {"video", video},
          {"replay", {{"maxSeconds", 120}, {"maxMb", 1024}}},
          {"game", {{"autoRecord", false}}},
          {"audio",
           {{"sources",
             {{{"id", "game"}, {"name", "Game"}, {"kind", "process"},
               {"window", std::string("Shard scenario:ShardScenarioGame:") + kGame}, {"gain", 1.0}, {"enabled", true}}}}}}};
}

void waitCaptured(const Core& core)
{
  core.wait("capture.subject", 30'000, [](const json& p) { return p.value("kind", "") == "game"; });
  core.waitLog("hook_healthy=true", 30'000);
}

void waitBuffered(const Core& core, int seconds)
{
  core.wait("ring.stats", (seconds + 15) * 1000, [=](const json& p) { return p.value("secondsBuffered", 0) >= seconds; }, core.mark());
}

json saveClip(Core& core, double seconds)
{
  const size_t from = core.mark();
  core.call("clip.save", {{"durationSec", seconds}});
  const json saved = core.wait("", 40'000, [](const json& p) { return p.contains("actualSec") || p.contains("code"); }, from);
  check(saved.contains("actualSec"), saved.contains("code") ? "saving works: " + saved.value("message", "") : "saving works");
  return saved;
}

// Frames that show something else than the one before.
int movingFrames(const MediaFile& file)
{
  int count = 0;
  for (size_t i = 1; i < file.video.size(); ++i)
    count += file.video[i].hash != file.video[i - 1].hash;
  return count;
}

double longestGapMs(const MediaFile& file)
{
  double longest = 0;
  for (size_t i = 1; i < file.video.size(); ++i)
    longest = std::max(longest, file.video[i].time - file.video[i - 1].time);
  return longest * 1000;
}

MediaFile readSaved(const std::string& path, const char* what, bool interrupted = false)
{
  MediaFile file = readMedia(path, interrupted);
  check(file.error.empty(), std::string(what) + " decodes" + (file.error.empty() ? "" : ": " + file.error));
  check(!file.video.empty() && !file.audio.empty(), std::string(what) + " has picture and sound");
  std::printf("      %dx%d %s, %.3f s, %zu frames (%d moving), longest gap %.1f ms; %zu audio tracks, %.3f s\n", file.width,
              file.height, file.videoCodec.c_str(), file.duration, file.video.size(), movingFrames(file), longestGapMs(file),
              file.audio.size(), file.audio.front().end() - file.audio.front().start);
  return file;
}

void checkSound(const Game& game, const MediaFile& file, const char* what, double maxOffsetMs = 45)
{
  const AudioTrack& track = file.audio.front();
  check(track.gaps == 0, format("%s: the sound has no gaps (%d)", what, track.gaps));
  check(std::abs(track.end() - file.videoEnd()) < 0.15,
        format("%s: sound and picture end together (%.0f ms apart)", what, (track.end() - file.videoEnd()) * 1000));
  const std::vector<double> flashes = flashTimes(file);
  const std::vector<double> beeps = beepTimes(track);
  const Sync sync = measureSync(flashes, beeps);
  check(sync.pairs >= 2, format("%s: flashes and beeps were recorded (%d pairs of %zu flashes, %zu beeps)", what, sync.pairs,
                                flashes.size(), beeps.size()));
  if (sync.pairs < 2) {
    std::string list = "      flashes:";
    for (const double t : flashes)
      list += format(" %.3f", t);
    list += "\n      beeps:";
    for (const double t : beeps)
      list += format(" %.3f", t);
    std::printf("%s\n      video %.3f-%.3f s, sound %.3f-%.3f s\n", list.c_str(), file.video.front().time, file.videoEnd(),
                track.start, track.end());
  }
  // Windows queues what such a device takes too early and gives the core no
  // sign of it, so this says something about the device and not about Shard.
  if (const int uneven = game.soundUnevenMs(); uneven > 25) {
    std::printf("skip  %s: in sync (sound %+.1f ms, varies by %.1f ms): the output device is uneven by %d ms. "
                "Set SHARD_TEST_OUTPUT to a part of another output's name.\n",
                what, sync.medianMs, sync.worstMs, uneven);
    return;
  }
  check(std::abs(sync.medianMs) <= maxOffsetMs && sync.worstMs <= 40,
        format("%s: in sync (sound %+.1f ms, varies by %.1f ms)", what, sync.medianMs, sync.worstMs));
}

void checkShutdown(Core& core) { check(core.shutdown() == 0, "the core stops cleanly"); }

// --- scenarios ----------------------------------------------------------------

// The game keeps moving in clips while it is in the background, covered by other
// windows, and minimised; a clip has the length that was asked for.
void states()
{
  Core core(g_core, gameConfig(), {kGame});
  Game game;
  waitCaptured(core);
  waitBuffered(core, 8);
  for (const char* state : {"background", "minimized", "restored"}) {
    if (!std::strcmp(state, "minimized"))
      game.minimize();
    if (!std::strcmp(state, "restored"))
      game.restore();
    pause(6);
    const json saved = saveClip(core, 5);
    check(std::abs(saved.value("actualSec", 0.0) - 5) < 0.6, format("%s: the clip has 5 s (%.2f)", state, saved.value("actualSec", 0.0)));
    const MediaFile file = readSaved(saved["path"], state);
    check(file.width == 1280 && file.height == 720, format("%s: 1280x720", state));
    check(movingFrames(file) > static_cast<int>(file.video.size()) * 9 / 10, format("%s: the picture moves", state));
    check(longestGapMs(file) < 70, format("%s: no long gap", state));
    checkSound(game, file, state);
  }
  checkShutdown(core);
}

// Many clips of different lengths, saved while the buffer is already dropping
// its oldest part.
void saves()
{
  json config = gameConfig();
  config["replay"]["maxSeconds"] = 10;
  Core core(g_core, config, {kGame});
  Game game;
  waitCaptured(core);
  waitBuffered(core, 9);
  const char* wanted = std::getenv("SHARD_SCENARIO_SAVES");
  for (int i = 0; i < (wanted ? std::atoi(wanted) : 40); ++i) {
    const double seconds = std::array{3, 5, 8, 1, 30}[static_cast<size_t>(i % 5)];
    const json saved = saveClip(core, seconds);
    const MediaFile file = readMedia(saved["path"]);
    const double expected = std::min(seconds, 9.0);
    check(file.error.empty() && file.duration > expected - 0.6 && !file.audio.empty() && file.audio[0].gaps == 0,
          format("clip %d: %.2f s of %.0f%s%s", i + 1, file.duration, seconds, file.error.empty() ? "" : ", ", file.error.c_str()));
    pause(0.35);
  }
  checkShutdown(core);
}

// The window changes size while recording with a fixed output size: one file,
// and the replay buffer keeps its history.
void continuity()
{
  Core core(g_core, gameConfig({{"preset", "custom"}, {"custom", true}, {"bitrateKbps", 5000}, {"fps", 60}, {"width", 960}, {"height", 540}}),
            {kGame});
  Game game;
  waitCaptured(core);
  waitBuffered(core, 5);
  const size_t from = core.mark();
  core.call("recording.start");
  core.wait("recording.state", 15'000, [](const json& p) { return p.value("active", false); }, from);
  // Same aspect ratio only: a new aspect still resets the video and starts a
  // new file (docs/CAPTURE.md, as in the old app).
  for (const auto& [width, height] : {std::pair{1600, 900}, std::pair{1024, 576}}) {
    pause(3);
    game.resize(width, height);
    pause(4);
  }
  int buffered = 0;
  for (const Event& stats : core.events("ring.stats", from)) {
    const int now = stats.params.value("secondsBuffered", 0);
    check(now + 1 >= buffered, format("the replay buffer keeps its history (%d s)", now));
    buffered = std::max(buffered, now);
  }
  const size_t stop = core.mark();
  core.call("recording.stop");
  const json state = core.wait("recording.state", 20'000, [](const json& p) { return !p.value("active", true); }, stop);
  std::set<std::string> paths;
  for (const Event& event : core.events("recording.state", from))
    paths.insert(event.params.value("path", ""));
  paths.erase("");
  check(paths.size() == 1, format("one recording (%zu files)", paths.size()));
  const MediaFile file = readSaved(*paths.begin(), "recording");
  check(file.width == 960 && file.height == 540, "960x540");
  check(file.duration > 13, format("the recording is complete (%.1f s)", file.duration));
  checkSound(game, file, "recording");
  const json all = saveClip(core, 0);
  check(readSaved(all["path"], "whole buffer").duration > buffered - 2.0, "the whole buffer can be saved");
  checkShutdown(core);
}

// New video settings while recording: the recording goes on in a second file
// and the buffer fills again.
void settings()
{
  Core core(g_core, gameConfig(), {kGame});
  Game game;
  waitCaptured(core);
  waitBuffered(core, 4);
  const size_t from = core.mark();
  core.call("recording.start");
  pause(4);
  core.call("config.set", {{"video", {{"preset", "high"}, {"fps", 30}}}});
  pause(6);
  core.call("recording.stop");
  core.wait("recording.state", 20'000, [](const json& p) { return !p.value("active", true); }, core.mark() - 1);
  std::set<std::string> paths;
  for (const Event& event : core.events("recording.state", from))
    if (const std::string path = event.params.value("path", ""); !path.empty())
      paths.insert(path);
  check(paths.size() == 2, format("the recording continued in a second file (%zu files)", paths.size()));
  double seconds = 0;
  for (const std::string& path : paths) {
    const MediaFile file = readSaved(path, "part");
    seconds += file.duration;
  }
  check(seconds > 8, format("little is missing between the parts (%.1f of 10 s)", seconds));
  waitBuffered(core, 4);
  const MediaFile clip = readSaved(saveClip(core, 3)["path"], "clip");
  check(clip.video.size() >= 80 && clip.video.size() <= 100, format("30 fps (%zu frames in 3 s)", clip.video.size()));
  checkShutdown(core);
}

// The core dies in the middle of a recording: the file can still be played.
void crash()
{
  Core core(g_core, gameConfig(), {kGame});
  Game game;
  waitCaptured(core);
  core.call("recording.start");
  const json state = core.wait("recording.state", 15'000, [](const json& p) { return p.value("active", false); });
  pause(6);
  core.kill();
  const MediaFile file = readSaved(state["path"], "interrupted recording", true);
  check(file.duration > 3.5, format("at most the last moments are missing (%.1f of 6 s)", file.duration));
}

// A second program keeps the GPU completely busy. Frames may be lost, but they
// are counted, the sound stays whole and in sync, and everything is normal
// again as soon as the load is gone.
void stress()
{
  Core core(g_core, gameConfig(), {kGame});
  Game game;
  waitCaptured(core);
  waitBuffered(core, 4);
  core.call("recording.start");
  const json started = core.wait("recording.state", 15'000, [](const json& p) { return p.value("active", false); });
  pause(3);
  size_t loaded = core.mark();
  {
    const Child load(g_programs / "shard_gpu_stress_fixture.exe", L"", nullptr, nullptr,
                     {{"SHARD_STRESS_PHASES", "1:0,60:1"}, {"SHARD_STRESS_WIDTH", "1280"}, {"SHARD_STRESS_HEIGHT", "720"}});
    pause(13);
  }
  const size_t after = core.mark();
  pause(8);
  double busiest = 0;
  int lost = 0, backlog = 0;
  std::set<std::string> causes;
  for (const Event& event : core.events("perf.stats", loaded)) {
    const json& p = event.params;
    busiest = std::max(busiest, p["gpu"].value("engine3d", 0.0));
    lost += p.value("lagged", 0) + p.value("stalled", 0);
    backlog = std::max(backlog, p.value("backlogMs", 0));
    if (p.value("cause", "ok") != "ok")
      causes.insert(p["cause"]);
  }
  std::string causeList;
  for (const std::string& cause : causes)
    causeList += " " + cause;
  std::printf("      GPU %.0f%%, %d frames lost, causes:%s\n", busiest, lost, causeList.c_str());
  check(busiest > 90, "the GPU was saturated");
  const auto calm = core.events("perf.stats", after);
  int lostAfter = 0;
  for (size_t i = 3; i < calm.size(); ++i)
    lostAfter += calm[i].params.value("lagged", 0) + calm[i].params.value("stalled", 0);
  check(lostAfter <= 3, format("no frames are lost once the load is gone (%d)", lostAfter));
  const size_t stop = core.mark();
  core.call("recording.stop");
  const json stopped = core.wait("recording.state", 20'000, [](const json& p) { return !p.value("active", true); }, stop);
  const MediaFile file = readSaved(started["path"], "recording");
  const int expected = static_cast<int>(std::lround(file.videoEnd() * 60)) + 1;
  const int missing = expected - static_cast<int>(file.video.size());
  check(std::abs(missing - lost) <= 12, format("every missing frame was counted (%d missing, %d counted)", missing, lost));
  checkSound(game, file, "recording");
  checkShutdown(core);
}

// ---- Switching between games by focus (opt-in: it takes the foreground) ----

// Brings a window to the front the way alt-tab does. Windows hands the
// foreground only to a process that just had input, hence the Alt tap.
bool focus(HWND window)
{
  if (IsIconic(window))
    ShowWindow(window, SW_RESTORE);
  INPUT keys[2] = {};
  keys[0].type = keys[1].type = INPUT_KEYBOARD;
  keys[0].ki.wVk = keys[1].ki.wVk = VK_MENU;
  keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(2, keys, sizeof(INPUT));
  SetForegroundWindow(window);
  return GetForegroundWindow() == window;
}

void holdFocus(const Game& game, double seconds)
{
  const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (std::chrono::steady_clock::now() < end) {
    focus(game.window);
    pause(std::min(1.0, std::chrono::duration<double>(end - std::chrono::steady_clock::now()).count()));
  }
}

bool healthyHook(const Core& core, const std::string& exe, size_t from)
{
  const std::string log = core.log();
  size_t at = std::min(from, log.size());
  while ((at = log.find("[capture-health]", at)) != std::string::npos) {
    const size_t end = log.find('\n', at);
    const std::string line = log.substr(at, end == std::string::npos ? std::string::npos : end - at);
    if (line.find("subject_exe=" + exe + " ") != std::string::npos && line.find("hook_healthy=true") != std::string::npos &&
        line.find("selected_backend=hook") != std::string::npos)
      return true;
    at = end == std::string::npos ? log.size() : end;
  }
  return false;
}

void waitHealthyHook(const Core& core, const Game& game, const std::string& exe, size_t from, const std::string& what)
{
  for (int i = 0; i < 30 && !healthyHook(core, exe, from); ++i) {
    focus(game.window);
    pause(1);
  }
  check(healthyHook(core, exe, from), what + ": hook frames from " + exe);
}

// Focuses `game` and keeps it in front until capture follows. Returns the
// time from the first accepted focus to the switch, in ms.
int switchTo(const Core& core, const Game& game, const std::string& exe)
{
  const size_t from = core.mark();
  for (int i = 0; i < 40 && !focus(game.window); ++i)
    pause(0.25);
  const auto focused = std::chrono::steady_clock::now();
  for (int tick = 0;; ++tick) {
    for (const Event& event : core.events("capture.subject", from))
      if (event.params.value("kind", "") == "game" && event.params.value("name", "") == exe)
        return static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - focused).count());
    if (std::chrono::steady_clock::now() - focused > std::chrono::seconds(15))
      fail("capture never followed the focus to " + exe);
    if (tick % 5 == 0)
      focus(game.window);
    pause(0.2);
  }
}

// Two games with different aspect ratios: a new game or a short alt-tab does
// not take capture, holding focus does after the 5 s debounce, a game that
// already holds the hook gets frames again, and the replay history survives
// every switch in one format. Closing the game in front falls back to the
// other one at once.
void swap()
{
  if (!std::getenv("SHARD_TEST_FOCUS")) {
    std::printf("skipped: switching games takes the foreground; set SHARD_TEST_FOCUS=1 as well\n");
    std::exit(77);
  }
  const std::string a = "shard_swap_a.exe";
  const std::string b = "shard_swap_b.exe";
  json config = gameConfig();
  config["replay"]["maxSeconds"] = 300;
  Core core(g_core, config, {a, b});
  for (const std::string& copy : {a, b})
    fs::copy_file(g_programs / kGame, core.folder() / copy, fs::copy_options::overwrite_existing);

  const size_t first = core.mark();
  Game gameA(L"1280 720 focus silent", (core.folder() / a).string().c_str());
  core.wait("capture.subject", 60'000, [&](const json& p) { return p.value("name", "") == a; }, first);
  waitHealthyHook(core, gameA, a, 0, "first game");
  core.waitLog("canvas 1280x720, resized=true", 30'000);
  holdFocus(gameA, 8);
  const size_t history = core.mark();
  const auto historyStart = std::chrono::steady_clock::now();
  const size_t logAfterWarm = core.log().size();

  const size_t flick = core.mark();
  Game gameB(L"960 720 focus silent", (core.folder() / b).string().c_str());
  holdFocus(gameA, 7);
  holdFocus(gameB, 2);
  holdFocus(gameA, 7);
  bool tookOver = false;
  for (const Event& event : core.events("capture.subject", flick))
    tookOver |= event.params.value("name", "") == b;
  check(!tookOver, "a new game and a 2 s alt-tab keep the current game");

  const std::array<std::pair<const Game*, const char*>, 3> switches = {
      {{&gameB, "first switch to B"}, {&gameA, "back to A"}, {&gameB, "back to B"}}};
  for (const auto& [game, label] : switches) {
    const std::string& exe = game == &gameA ? a : b;
    const size_t from = core.log().size();
    const int latency = switchTo(core, *game, exe);
    check(latency >= 4000 && latency <= 10'000, format("%s after %d ms (the debounce is 5 s)", label, latency));
    waitHealthyHook(core, *game, exe, from, label);
    holdFocus(*game, 4);
    if (std::string(label).rfind("back", 0) == 0)
      check(core.log().find("helper=existing_hook", from) != std::string::npos, format("%s: the hook already in the game is used", label));
  }

  int peak = 0;
  bool kept = true;
  for (const Event& stats : core.events("ring.stats", history)) {
    const int now = stats.params.value("secondsBuffered", 0);
    kept &= now + 1 >= peak;
    peak = std::max(peak, now);
  }
  check(kept, "the switches keep the replay history");
  const std::string switchLog = core.log().substr(logAfterWarm);
  check(switchLog.find("replay buffer restarted") == std::string::npos, "no switch restarted the replay buffer");
  check(switchLog.find("reason=subject_switch") != std::string::npos, "the log says why the history was kept");

  const json all = saveClip(core, 0);
  const double span = std::chrono::duration<double>(std::chrono::steady_clock::now() - historyStart).count();
  check(all.value("actualSec", 0.0) >= span - 3, format("the saved history spans the switches (%.1f of %.1f s)", all.value("actualSec", 0.0), span));
  const MediaFile file = readSaved(all["path"], "whole history");
  check(file.width == 1280 && file.height == 720, "one format: 1280x720");

  const size_t closing = core.mark();
  gameB.process.kill();
  core.wait("capture.subject", 10'000, [&](const json& p) { return p.value("name", "") == a; }, closing);
  check(true, "closing the game in front moves capture to the other one");
  checkShutdown(core);
}

// Quitting while a recording runs and a clip is being saved: both are finished
// and reported, or the app would never know about the files.
void quit()
{
  Core core(g_core, gameConfig(), {kGame});
  Game game;
  waitCaptured(core);
  core.call("recording.start");
  waitBuffered(core, 5);
  const size_t from = core.mark();
  core.call("clip.save", {{"durationSec", 4}});
  checkShutdown(core);
  const auto ended = core.events("recording.state", from);
  check(ended.size() == 1 && ended[0].params.value("active", true) == false, "the end of the recording is reported");
  const auto saved = core.events("clip.saved", from);
  check(saved.size() == 1, "the clip is reported");
  readSaved(ended[0].params["path"], "recording");
  readSaved(saved[0].params["path"], "clip");
}

// The core replaces a hook that stays without a picture. The new one has to
// find the game as well, which shows its first frame only after 55 s: the core
// asks five times, 3 s apart, before it replaces the hook. A hook without a
// picture counts as degraded at about the same time, and then every attempt
// takes 15 s; so the replacement comes after 33 or 48 s.
void late()
{
  Core core(g_core, gameConfig(), {kGame});
  Game game(L"1280 720 late");
  core.waitLog("recreated stalled game hook", 54'000);
  core.waitLog("hook_healthy=true", 30'000);
  check(true, "the replaced hook captures the game");
  waitBuffered(core, 4);
  const json saved = saveClip(core, 3);
  const MediaFile file = readSaved(saved["path"], "clip");
  check(movingFrames(file) > static_cast<int>(file.video.size()) * 9 / 10, "the picture moves");
  checkShutdown(core);
}

const std::pair<const char*, void (*)()> kScenarios[] = {
    {"states", states}, {"saves", saves}, {"continuity", continuity}, {"settings", settings}, {"crash", crash}, {"quit", quit}, {"late", late}, {"swap", swap}, {"stress", stress}};

} // namespace

static ULONG CALLBACK displayChanged(PVOID context, ULONG type, PVOID setting)
{
  const auto* change = static_cast<const POWERBROADCAST_SETTING*>(setting);
  if (type == PBT_POWERSETTINGCHANGE && change && change->DataLength >= sizeof(DWORD))
    static_cast<std::atomic<int>*>(context)->store(static_cast<int>(*reinterpret_cast<const DWORD*>(change->Data)));
  return ERROR_SUCCESS;
}

// While the displays sleep the core leaves a failing capture alone, so the
// scenarios need them on. Nobody is at the PC when they are off, so moving the
// mouse by a pixel to wake them disturbs nobody.
static void keepDisplaysOn()
{
  SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
  static std::atomic<int> state{-1};
  DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS parameters = {displayChanged, &state};
  HPOWERNOTIFY registration = nullptr;
  if (PowerSettingRegisterNotification(&GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_CALLBACK, &parameters, &registration) != ERROR_SUCCESS)
    return;
  for (int i = 0; i < 20 && state < 0; ++i)
    Sleep(50);
  if (state == 0) {
    INPUT moves[2] = {};
    moves[0].type = moves[1].type = INPUT_MOUSE;
    moves[0].mi = {1, 0, 0, MOUSEEVENTF_MOVE, 0, 0};
    moves[1].mi = {-1, 0, 0, MOUSEEVENTF_MOVE, 0, 0};
    SendInput(2, moves, sizeof(INPUT));
    for (int i = 0; i < 100 && state == 0; ++i)
      Sleep(100);
    if (state == 0)
      std::printf("note: the displays stay off; the core does not recover captures meanwhile\n");
    else
      Sleep(3000); // monitors come back one after the other
  }
  PowerSettingUnregisterNotification(registration);
}

int main(int argc, char** argv)
{
  if (argc < 4) {
    std::fprintf(stderr, "usage: shard_scenario_tests <scenario> <shardcore.exe> <program folder>\n");
    return 2;
  }
  // They open a window, play beeps and load the GPU on the tester's machine,
  // so they run only when asked for.
  if (!std::getenv("SHARD_SCENARIOS")) {
    std::printf("skipped: set SHARD_SCENARIOS=1 to run the capture scenarios\n");
    return 77;
  }
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  keepDisplaysOn();
  g_core = argv[2];
  g_programs = argv[3];
  for (const auto& [name, run] : kScenarios)
    if (!std::strcmp(name, argv[1])) {
      try {
        run();
        return 0;
      } catch (const Failure& failure) {
        std::printf("failed: %s\n", failure.text.c_str());
        return 1;
      } catch (const std::exception& error) {
        std::printf("failed: %s\n", error.what());
        return 1;
      }
    }
  std::fprintf(stderr, "unknown scenario %s\n", argv[1]);
  return 2;
}
