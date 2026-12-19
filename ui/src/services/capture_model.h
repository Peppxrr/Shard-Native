// Turns the core's state and events into the CaptureStatus a page shows. Pure:
// the caller passes the time, so every case can be tested and the sample data
// behaves like the real thing.
#pragma once

#include "services/app_services.h"

#include "shard/policy/clip_saves.h"

namespace shard::ui::services {

class CaptureModel {
public:
  // Failsafe for a core that never reports a save's result: after this long
  // without any news about saves, the page stops showing one. Far beyond any
  // normal save.
  static constexpr double kSaveStallMs = 5 * 60 * 1000;

  const CaptureStatus& status() const { return status_; }

  // These return true when the status changed.
  bool configure(const contract::Settings& settings); // buffer length, frame rate
  bool connected(const contract::CoreState& state, double now);
  bool disconnected();
  bool apply(const std::string& event, const nlohmann::json& params, double now);
  bool sessions(const std::vector<contract::GameSessionInfo>& sessions);
  // Fresh facts about the running capture, from a later state.get.
  bool session(const contract::PerfSession& session);
  bool icon(const std::string& gameId, const std::string& path);
  // Recording priority covers games that run as administrator.
  bool hotkeysReachElevated(bool covered);
  // Windows only: elsewhere no game is out of reach.
  void setElevationMatters(bool matters) { elevationMatters_ = matters; }

  bool saveRequested(double now);                       // clip.save was sent
  bool saveAnswered(const nlohmann::json& reply, double now); // its reply; null after a failure
  bool tick(double now); // gives up on stalled saves

private:
  void noteSample(const contract::PerfSample& sample);
  void noteSession();
  bool update(); // derived fields and notices; compares with what was shown

  CaptureStatus status_;
  std::vector<contract::GameSessionInfo> sessions_;
  std::vector<LossSpan> losses_;
  policy::ClipSaveTracker saves_;
  int requesting_ = 0;
  double savesChangedAt_ = 0;
  double configuredFps_ = 0;
  bool covered_ = false;
  bool elevationMatters_ = false;
  bool slowDrive_ = false;
  std::string slowDriveDetail_;
};

// Losses as seconds from the oldest buffered frame: 0 is the left end,
// status.bufferedSeconds the live edge. Clipped to the buffer.
struct BufferLoss {
  double start = 0;
  double end = 0;
  double frames = 0;
  std::string cause;
};
std::vector<BufferLoss> bufferLoss(const CaptureStatus& status);

} // namespace shard::ui::services
