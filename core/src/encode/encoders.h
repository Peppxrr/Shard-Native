// Which video encoders exist on this machine, which one to use, and the output
// size, frame rate and bitrate of each quality preset.
//
// Encoder ids are the OBS ids the old app stored in settings.json, so existing
// settings keep working; the catalog maps them to FFmpeg encoders.
#pragma once

#include "config.h"
#include "encode/encoder_catalog.h"

#include <mutex>
#include <string>
#include <vector>

namespace shard {

class App;

struct VideoEncoderInfo {
  std::string id;
  std::string label;
  std::string codec;
  std::string vendor;
  bool hardware = false;
};

class EncoderManager {
public:
  // Without an app only the preset policy is available, which is how RPC
  // compares two configurations.
  explicit EncoderManager(const Config& config, App* app = nullptr);

  // Encoders that opened successfully on this machine. The first call probes
  // the hardware (a few hundred ms). One that the GPU should have but that
  // failed, for example because other programs use all NVENC sessions, is
  // tried again at most every ten seconds.
  std::vector<VideoEncoderInfo> availableVideoEncoders() const;
  // Ids to try in order for a setting ("auto" or an id) at this output size.
  // Never empty: the CPU encoder is last.
  std::vector<std::string> videoEncoderCandidates(const std::string& requested, int width = 0, int height = 0) const;
  std::string resolveVideoEncoderId(const std::string& requested) const;

  void effectiveVideoParams(int baseW, int baseH, int& width, int& height, int& fps, int& bitrateKbps) const;
  int effectiveBitrateKbps() const;

private:
  bool available(const char* id) const;

  const Config& config_;
  App* app_;
  mutable std::mutex probeMutex_;
  struct Probe {
    const char* id;
    bool ok = false;
    bool retry = false;
    int64_t atUs = 0;
  };
  void probe(Probe& probe) const; // probeMutex_ held
  mutable std::vector<Probe> probes_;
};

} // namespace shard
