// Test material for the replay ring, the recorder and the MP4 writer: real
// encoded streams whose content can be recognised again after decoding, a
// packet source to play them into the code under test, and a decoder.
//
// Content time runs in video ticks from 0. Every frame shows its tick as a
// block pattern. Every audio track beeps at each full second.
#pragma once

#include "events.h"
#include "lag_source.h"
#include "media/packet_source.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace shard::fixture {

struct EncodeSpec {
  std::string codec = "h264"; // h264 | hevc | av1
  int fps = 60;
  double seconds = 10;
  int gop = 120;
  int bframes = 0;
  int tracks = 2;
  std::set<int> dropped; // ticks the encoder never saw
};

struct Material {
  MediaFormat format;
  std::vector<EncodedPacket> video;              // dts order
  std::vector<std::vector<EncodedPacket>> audio; // by track

  // The same material with tick 0 moved to `tick` on the media clock.
  Material at(int64_t tick) const;
  // All packets in the order a live session delivers them: by dts, with video
  // `latencyUs` later.
  std::vector<EncodedPacket> arrival(int64_t latencyUs) const;
};

Material encode(const EncodeSpec& spec);

struct DecodedTrack {
  std::string title;
  std::vector<float> samples; // left channel; index 0 is presentation time 0
  std::vector<double> beeps;  // onset of each beep, seconds
};

struct DecodedFrame {
  double time = 0; // presentation time, seconds
  int tick = 0;    // content tick read back from the picture
};

struct DecodedFile {
  std::vector<DecodedFrame> video;
  std::vector<DecodedTrack> audio;
  double videoSeconds = 0; // track durations as the container states them
  std::vector<double> audioSeconds;
  std::string videoTag; // fourcc
  bool rec709Limited = false;
  int decodeErrors = 0;
};

// Plays the file with libavformat/libavcodec, honouring edit lists.
DecodedFile decodeFile(const std::string& path);

// Types of the top-level boxes in file order.
std::vector<std::string> topLevelBoxes(const std::string& path);

class FakeSource final : public PacketSource {
public:
  explicit FakeSource(MediaFormat format) : format_(std::move(format)) {}

  bool attach(PacketSink& sink, MediaFormat& format, std::string& error) override;
  void detach(PacketSink& sink) override;
  // Behaves like the real hub: true once both media have passed `mediaUs`.
  bool waitDelivered(int64_t mediaUs, int timeoutMs) override;

  void deliver(const EncodedPacket& packet);
  void deliver(const std::vector<EncodedPacket>& packets)
  {
    for (const auto& packet : packets)
      deliver(packet);
  }
  void fail(const std::string& message);

  std::atomic<bool> refuse{false};
  std::atomic<int> attaches{0};
  size_t sinks() const;

  struct Wait {
    int64_t mediaUs;
    int timeoutMs;
    std::thread::id thread;
    size_t sinks; // attached when the wait began
  };
  std::vector<Wait> waits() const; // every waitDelivered() call

private:
  struct Entry {
    PacketSink* sink;
    std::shared_ptr<std::atomic<bool>> started;
  };
  MediaFormat format_;
  mutable std::shared_mutex mutex_; // exclusive in detach: waits for callbacks
  std::vector<Entry> sinks_;
  std::atomic<bool> failed_{false};
  std::atomic<int64_t> videoDeliveredUs_{INT64_MIN};
  std::atomic<int64_t> audioDeliveredUs_{INT64_MIN};
  mutable std::mutex waitsMutex_;
  std::vector<Wait> waits_;
};

// Records events in emission order.
class EventLog {
public:
  struct Entry {
    std::string type;
    nlohmann::json params;
  };

  EventLog();
  Events& events() { return events_; }
  std::vector<Entry> entries() const;
  size_t count(const std::string& type) const;
  // The n-th (from 0) event of `type`; null JSON on timeout.
  nlohmann::json wait(const std::string& type, size_t n = 0, int timeoutMs = 15000);

private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<Entry> entries_;
  Events events_;
};

// Remembers the bounds the code under test asked about.
class FakeLag final : public LagSource {
public:
  nlohmann::json lagJson(int64_t startUs, int64_t endUs) const override;
  mutable std::mutex mutex;
  mutable int64_t startUs = 0;
  mutable int64_t endUs = 0;
  nlohmann::json answer;
};

// A unique directory under the system temp folder, removed at the end.
class TempDir {
public:
  explicit TempDir(const std::string& name);
  ~TempDir();
  std::string path() const;
  size_t files() const;

private:
  std::filesystem::path path_;
};

// Test assertions: counted, with the process exit code at the end.
void check(bool condition, const char* text, const char* file, int line);
void section(const std::string& name);
int finish();

#define CHECK(condition) ::shard::fixture::check((condition), #condition, __FILE__, __LINE__)

} // namespace shard::fixture
