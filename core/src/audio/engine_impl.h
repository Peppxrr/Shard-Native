// The AudioEngine implementation over an injectable CaptureBackend, so routing,
// live reconfiguration and fallbacks can be tested without audio hardware.
#pragma once

#include "audio/audio_engine.h"
#include "audio/capture_backend.h"

#include <memory>
#include <string>
#include <vector>

namespace shard::audio {

struct StreamDiagnostics {
  std::string name;
  StreamState state = StreamState::Starting;
  uint32_t mixes = 0;
  float correctionPpm = 0;
  float offsetMs = 0;
  float delayMs = 0;
  bool arrivalTimed = false;
  uint32_t gaps = 0;
  uint32_t resyncs = 0;
  uint64_t lateFrames = 0;
};

class DiagnosticEngine : public AudioEngine {
public:
  // Streams of the current configuration, for tests and shard_audio_probe.
  virtual std::vector<StreamDiagnostics> streams() const = 0;
};

std::unique_ptr<DiagnosticEngine> createEngine(std::unique_ptr<CaptureBackend> backend);

} // namespace shard::audio
