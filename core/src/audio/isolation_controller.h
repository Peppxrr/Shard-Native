// Live side of per-application audio isolation (decisions: audio_isolation.h).
//
// Owns the isolated App rows and the filtered Desktop rows while at least one
// App row is isolated. Every pass compares a process snapshot and the audio
// sessions of the selected output devices with the streams that run, and says
// which ones the rows need now; the engine opens and closes them. Passes run
// about once a second and right after a session was created, so applications
// can start, stop and change devices without touching encoders, the replay
// ring or recordings.
//
// When process capture or session enumeration keeps failing, every Desktop row
// falls back to capturing its whole device, so no audio is lost. Isolated apps
// are then also heard there until a Desktop or isolated App row changes.
//
// Control thread only.
#pragma once

#include "audio/capture_backend.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace shard::audio {

struct IsolationRow {
  enum class Kind { App, Desktop };
  Kind kind = Kind::App;
  size_t configuredIndex = 0;
  std::string name;
  std::string exe;      // App rows: lowercase executable basename
  std::string deviceId; // Desktop rows: output device id or "default"

  bool operator==(const IsolationRow&) const = default;
};

class IsolationController {
public:
  struct Wanted {
    size_t configuredIndex = 0;
    StreamSpec spec;
    std::string name;
  };
  // The running stream of a row, or null.
  using StreamLookup = std::function<const CaptureStream*(size_t configuredIndex, const StreamSpec&)>;

  // `wake` asks for an early pass; it is called from OS threads.
  IsolationController(CaptureBackend& backend, std::function<void()> wake);
  ~IsolationController();

  // Empty rows stop isolation. An unchanged configuration changes nothing, so
  // a gain change neither restarts captures nor retries a degraded state.
  void configure(std::vector<IsolationRow> rows, std::vector<std::string> isolatedExes);
  bool active() const { return !rows_.empty(); }
  bool degraded() const { return degraded_; }

  std::vector<Wanted> reconcile(const StreamLookup& streams);

private:
  struct Capture {
    std::string exe;
    bool failureReported = false;
  };
  struct RowState {
    IsolationRow row;
    size_t desktopSlot = 0; // index into the plan's desktopRoots
    enum class Endpoint { Unknown, Available, Unavailable } endpoint = Endpoint::Unknown;
    std::string endpointId;
    std::unique_ptr<SessionScanner> scanner;
    std::set<uint32_t> sessionPids;
    uint32_t enumerationFailures = 0;
    bool pollingReported = false;
    bool systemSoundsReported = false;
    std::map<AudioProcessKey, Capture> captures;
  };

  std::string rowText(const RowState& state) const;
  EndpointSessions scan(RowState& state);
  void syncCaptures(RowState& state, const std::vector<AudioProcessKey>& desired, const AudioProcessForest& forest);
  void logSessionChanges(RowState& state, const EndpointSessions& sessions, const AudioProcessForest& forest);
  void logOverlaps(const IsolationPlan& plan);
  void checkHealth(const AudioProcessForest& forest, const StreamLookup& streams);
  void degrade(const std::string& reason);
  void stop();
  std::string apps() const;

  CaptureBackend& backend_;
  std::function<void()> wake_;
  std::vector<RowState> rows_;
  std::vector<std::string> isolatedExes_;
  std::set<std::string> isolatedSet_;
  // Shard's own core executable. Its process loopback captures register as
  // sessions on every endpoint they hear, yet capturing a core yields silence:
  // never attach this core (or another Shard core) as Desktop audio.
  std::set<std::string> ignoredExes_;
  size_t desktopRows_ = 0;
  bool degraded_ = false;
  bool stateReported_ = false;
  std::set<std::string> overlapKeys_;
};

} // namespace shard::audio
