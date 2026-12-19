// What the audio engine needs from an operating system: capture streams,
// device and session enumeration, and real-time thread helpers. Implemented in
// windows/ (WASAPI), in linux/ (PipeWire) and by a fake in the tests.
#pragma once

#include "audio/stream_feed.h"
#include "audio_isolation.h"

#include <nlohmann/json.hpp>

#include <compare>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::audio {

// What to capture. Two equal specs produce the same audio, so a running stream
// can be handed to another row or kept across a configuration change.
struct StreamSpec {
  enum class Kind {
    Input,             // microphone; target = device id or "default"
    Output,            // everything an output device plays; target as above
    AppWindow,         // the process owning a window of the executable `target`
    ProcessTree,       // what `process` and its children play, on any device
    ExceptProcessTree, // what every other process plays
  };
  Kind kind = Kind::Output;
  std::string target;
  AudioProcessKey process;

  auto operator<=>(const StreamSpec&) const = default;
};

enum class StreamState : int { Starting, Capturing, Failed };

// A stream owns its thread and its recovery: opening, retrying with backoff,
// following the default device and reopening an invalidated one all happen
// inside. It reports only its state. Destruction stops the stream and may wait
// for a device call to return, so streams are destroyed on the control thread.
class CaptureStream {
public:
  virtual ~CaptureStream() = default;
  virtual StreamState state() const = 0;
  // Failed attempts since the stream last captured, and the last error.
  virtual uint32_t failures() const = 0;
  virtual long lastError() const = 0;
  // Media clock time the current capture started, 0 when not capturing.
  virtual int64_t capturingSinceUs() const = 0;
};

// Result of looking at the audio sessions on one output device.
struct SessionScan {
  enum class Status {
    Available,
    EndpointGone, // unplugged, disabled or absent: the row is silent until it returns
    Failed,       // the query itself failed
  };
  Status status = Status::Failed;
  std::string reason; // EndpointGone: why; Failed: "stage=... hr=..."
  std::string endpointId;
  std::string endpointName;
  bool notifications = true; // false: new sessions are only found by polling
  bool systemSounds = false; // the device has the Windows system-sounds session
  EndpointSessions sessions;
};

class SessionScanner {
public:
  virtual ~SessionScanner() = default;
  virtual SessionScan scan() = 0;
};

class CaptureBackend {
public:
  static std::unique_ptr<CaptureBackend> create();
  virtual ~CaptureBackend() = default;

  // Kinds this system can capture. Rows that need another kind stay silent.
  virtual bool supports(StreamSpec::Kind kind) const = 0;

  // Returns immediately; the stream opens its device in the background and
  // pushes into `feed`, which must outlive it. `name` is used in diagnostics.
  virtual std::unique_ptr<CaptureStream> open(const StreamSpec& spec, const std::string& name, StreamFeed& feed) = 0;

  virtual bool processLoopbackSupported() const = 0;
  // Watches the sessions of one output device. `onNewSession` runs on an OS
  // thread and must only signal.
  virtual std::unique_ptr<SessionScanner> scanSessions(const std::string& deviceId, std::function<void()> onNewSession) = 0;
  virtual std::vector<AudioProcess> processes() = 0;
  virtual std::string ownExecutable() const = 0; // lowercase basename
};

// Scheduling class of an audio thread for the lifetime of the object, plus the
// per-thread OS state the role needs (COM on Windows).
class ThreadRole {
public:
  enum class Role { Control, Capture, Mix };
  ThreadRole(Role role, const char* name);
  ~ThreadRole();
  ThreadRole(const ThreadRole&) = delete;
  ThreadRole& operator=(const ThreadRole&) = delete;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Sleeps to a media clock deadline with about a millisecond of precision,
// without raising the system-wide timer resolution.
class DeadlineTimer {
public:
  DeadlineTimer();
  ~DeadlineTimer();
  DeadlineTimer(const DeadlineTimer&) = delete;
  DeadlineTimer& operator=(const DeadlineTimer&) = delete;
  void waitUntilUs(int64_t deadlineUs);

private:
  void* timer_ = nullptr;
};

} // namespace shard::audio
