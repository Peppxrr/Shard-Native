// The player's sound: mixes the plan's tracks ahead of time on its own thread,
// changes the speed without changing the pitch, and feeds the output device.
// The device's clock is what the pictures follow.
#pragma once

#include "audio_mixer.h"
#include "player_impl.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace shard::media {

// Where and how to play. Times are run time, see VideoFeed.
struct AudioRun {
  std::string path;
  std::vector<AudioTrackPlan> tracks;
  double length = 0; // of one pass over the timeline
  double from = 0;
  double rate = 1;
  bool loop = false;
  double end = 0; // run time at which playback stops when not looping
};

class PlaybackAudio {
public:
  // `id` is what prepare() returned, so late calls can be told apart.
  struct Events {
    // `time` was heard at steady-clock microsecond `atUs`.
    std::function<void(uint64_t id, double time, int64_t atUs)> clock;
    // The output device went away; prepare() again to move to the new one.
    std::function<void(uint64_t id)> lost;
    // There is no sound for this run. Play on without.
    std::function<void(uint64_t id, const std::string& reason)> unavailable;
  };

  PlaybackAudio(AudioOutputFactory outputs, Events events);
  ~PlaybackAudio();

  // None of these wait for the device. prepare() stops what is playing and
  // mixes ahead; run() starts the output as soon as enough is ready.
  uint64_t prepare(AudioRun run);
  void run(uint64_t id);
  void halt();

  void setGains(std::vector<AudioTrackPlan> tracks);
  void setLoop(bool loop, double end);
  void setVolume(double volume, bool muted);

  double bufferedMs() const;

private:
  struct Chunk {
    std::vector<float> samples;
    size_t next = 0; // in frames
    double time = 0; // of frame 0
    size_t frames() const { return samples.size() / 2; }
  };
  // Frames given to the device and what they carry.
  struct Played {
    int64_t first = 0;
    int64_t end = 0;
    double time = 0;
  };

  void work();
  bool begin(AudioRun& run);
  bool openFilter();
  void produce();
  void render(float* stereo, int frames);
  void heard(int64_t frame, int64_t atUs);

  Events events_;

  mutable std::mutex mutex_; // requests
  std::condition_variable wake_;
  bool quit_ = false;
  uint64_t requested_ = 0;
  bool active_ = false; // false: the request is to stop
  bool runRequested_ = false;
  AudioRun next_;
  bool loop_ = false;
  double end_ = 0;

  // Worker thread only.
  AudioRun current_;
  std::unique_ptr<AudioOutput> output_;
  bool started_ = false;
  std::string openPath_;
  std::vector<AudioTrackPlan> openTracks_;
  std::shared_ptr<AudioMixer> mixer_; // replaced under mutex_ for setGains()
  AudioFilter filter_;
  double filterStart_ = 0;
  int64_t filterOut_ = 0;
  double mixAt_ = 0; // next run time to mix
  bool finished_ = false;
  std::vector<float> block_;

  mutable std::mutex queueMutex_; // shared with the device's thread
  std::deque<Chunk> queue_;
  int64_t queued_ = 0; // frames
  std::deque<Played> played_;
  int64_t rendered_ = 0; // frames since the output started
  double nextTime_ = -1; // run time of the next frame; < 0: take what comes
  double timePerFrame_ = 1.0 / kAudioRate;
  bool drained_ = false; // everything up to the end is queued
  float gain_ = 1;
  uint64_t playingId_ = 0;
  std::atomic<float> targetGain_{1};

  std::thread worker_;
};

} // namespace shard::media
