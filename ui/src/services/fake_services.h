// The complete service facade in memory, with believable sample data. Pages
// are developed, photographed and tested against it: no core, no capture, no
// files outside a temporary folder.
#pragma once

#include "services/app_services.h"

namespace shard::ui::services {

enum class FakeScenario {
  Idle,       // connected, nothing to capture, full library
  Replay,     // a game is running and the replay buffer fills
  Recording,  // the same game with a recording in progress
  Problems,   // a game as administrator, failing hotkeys, dropped frames, a slow drive, storage over target
  Desktop,    // the desktop is captured, a clip is being saved
  CoreFailed, // the capture core gave up
  Starting,   // first seconds: no core, library not loaded yet
  Empty,      // new user: no clips, no games
};

// "idle", "replay", ... for a --scenario argument; nullopt when unknown.
std::optional<FakeScenario> fakeScenarioFromName(const std::string& name);
const std::vector<std::string>& fakeScenarioNames();

struct FakeOptions {
  FakeScenario scenario = FakeScenario::Replay;
  Executor executor; // required
  // Where sample thumbnails and icons are written. Empty: a unique folder in
  // the system temp directory, removed again with the services.
  std::string directory;
  // Fixed "now" so screenshots do not change from run to run; 0 = the clock.
  double now = 0;
  int clipCount = 200;
};

class FakeServices : public AppServices {
public:
  // Switches state and tells every subscriber.
  virtual void setScenario(FakeScenario scenario) = 0;
  // Moves time on: the buffer and recording grow and a perf sample arrives.
  // Call it once per second for a live-looking page.
  virtual void tick(double seconds) = 0;
  // Pretends a hotkey saved the last `seconds`: queued, then added.
  virtual void simulateClip(double seconds) = 0;
  // Feeds a running HotkeyService::beginCapture.
  virtual void simulateKey(const HotkeyCapture& capture) = 0;
};

std::unique_ptr<FakeServices> createFakeServices(FakeOptions options);

// A drawn landscape that depends only on its arguments; stands in for a frame
// of a game.
media::Image fakeFrame(uint32_t seed, double time, int width, int height);
// A plain rounded tile in `rgb` with a mark, standing in for a game's icon.
media::Image fakeIcon(uint32_t rgb);
// 0..1, smooth, the same for the same arguments on every machine.
double fakeNoise(uint32_t seed, double x);
uint32_t fakeHash(uint32_t value);

} // namespace shard::ui::services
