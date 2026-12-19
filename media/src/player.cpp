// Playback of a TimelinePlan. Three threads, all asleep while paused:
//   video   decodes a few pictures ahead of the playhead and does the seeks
//   audio   mixes ahead and feeds the device (PlaybackAudio)
//   pacing  wakes the UI when the next picture is due and notices the end
// The audio device's clock leads; without sound the system clock does.
#include "shard/media/player.h"

#include "hw_device.h"
#include "playback_audio.h"
#include "player_impl.h"
#include "video_feed.h"
#include "wait_timer.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace shard::media {

namespace {

// While a seek is running, what was decoded on the way is shown this often.
constexpr int64_t kInterimUs = 40'000;
// A seek that was overtaken by a newer one may still finish within this time:
// scrubbing backwards would otherwise start over on every mouse move and never
// show anything.
constexpr int64_t kFinishOvertakenUs = 80'000;
// A cut is prepared by the second decoder this long before it is due.
constexpr double kPrepareSec = 1.5;
constexpr double kPreparePausedSec = 0.25;
// Further behind than this, decoding every picture cannot catch up.
constexpr double kMaxLagSec = 0.4;
// The device clock ticks unevenly. Small differences are smoothed out.
constexpr double kClockJumpSec = 0.08;
constexpr double kClockSmoothing = 0.1;
// Playback goes on silently when the device does not report progress.
constexpr int64_t kAudioStartTimeoutUs = 2'000'000;
constexpr int kMaxAudioLosses = 3;

bool sameAudio(const TimelinePlan& a, const TimelinePlan& b)
{
  return std::equal(a.audio.begin(), a.audio.end(), b.audio.begin(), b.audio.end(),
                    [](const AudioTrackPlan& x, const AudioTrackPlan& y) {
                      return x.streamIndex == y.streamIndex && x.segments == y.segments;
                    });
}

// Times called "time" are run time: timeline time that keeps counting up
// across loops, see VideoFeed.
class PlayerImpl final : public Player {
public:
  PlayerImpl(const GpuContext& gpu, AudioOutputFactory outputs) : timer_(WaitTimer::create())
  {
    ff::init();
    if (gpu.d3d11Device || gpu.eglDisplay) {
      std::string error;
      device_ = hw::wrapDevice(gpu, error);
      if (!device_)
        ff::log("[media] decoding in software: " + error);
    }
    PlaybackAudio::Events events;
    events.clock = [this](uint64_t id, double time, int64_t atUs) { audioClock(id, time, atUs); };
    events.lost = [this](uint64_t id) { audioLost(id); };
    events.unavailable = [this](uint64_t id, const std::string& reason) { audioUnavailable(id, reason); };
    audio_ = std::make_unique<PlaybackAudio>(std::move(outputs), std::move(events));
    video_ = std::thread([this] { videoThread(); });
    pacing_ = std::thread([this] { pacingThread(); });
  }

  ~PlayerImpl() override
  {
    {
      std::lock_guard lock(mutex_);
      quit_ = true;
      wake_ = nullptr;
      audioId_ = 0;
    }
    videoWake_.notify_all();
    timer_->interrupt();
    video_.join();
    pacing_.join();
    audio_.reset();
  }

  void open(const std::string& path) override { load(path, true); }
  void close() override { load({}, false); }

  PlayerState state() const override
  {
    std::lock_guard lock(mutex_);
    return state_;
  }
  std::string error() const override
  {
    std::lock_guard lock(mutex_);
    return error_;
  }
  MediaInfo info() const override
  {
    std::lock_guard lock(mutex_);
    return info_;
  }

  void setPlan(const TimelinePlan& plan) override
  {
    std::lock_guard lock(mutex_);
    if (state_ == PlayerState::Loading)
      wantedPlan_ = plan;
    else if (state_ == PlayerState::Ready)
      usePlan(plan);
  }

  void play() override
  {
    std::lock_guard lock(mutex_);
    if (playing_)
      return;
    if (state_ == PlayerState::Loading) {
      playing_ = true; // starts once loaded
      return;
    }
    if (state_ != PlayerState::Ready || length_ <= 0)
      return;
    if (ended_ || (!loop_ && now() >= end_ - 1e-6))
      seekTo(0);
    playing_ = true;
    ended_ = false;
    audioLosses_ = 0;
    startAudio();
    videoWake_.notify_all();
  }

  void pause() override
  {
    std::lock_guard lock(mutex_);
    if (!playing_)
      return;
    stopClock();
    playing_ = false;
    audioId_ = 0;
    audio_->halt();
    timer_->interrupt();
  }

  bool playing() const override
  {
    std::lock_guard lock(mutex_);
    return playing_;
  }

  void setLoop(bool loop) override
  {
    std::lock_guard lock(mutex_);
    if (loop_ == loop)
      return;
    const double pass = passAt(now());
    loop_ = loop;
    if (state_ != PlayerState::Ready)
      return;
    end_ = (pass + 1) * length_;
    if (loop) {
      ended_ = false;
      feedEnded_ = false;
    } else {
      // Pictures of a next pass that will not come.
      std::erase_if(window_, [&](const Picture& picture) { return picture.time >= end_ - 1e-6; });
      feedRestart_ = true;
    }
    audio_->setLoop(loop_, end_);
    timer_->interrupt();
    videoWake_.notify_all();
  }

  void seek(double timelineSec) override
  {
    std::lock_guard lock(mutex_);
    if (!std::isfinite(timelineSec))
      return;
    if (state_ == PlayerState::Loading) {
      wantedPosition_ = timelineSec;
      return;
    }
    if (state_ != PlayerState::Ready)
      return;
    seekTo(timelineSec);
    if (playing_)
      startAudio();
  }

  void step(int frames) override
  {
    std::lock_guard lock(mutex_);
    if (state_ != PlayerState::Ready || frames == 0 || playing_)
      return;
    const double base = passAt(position_) * length_;
    if (seeking_) {
      // Keys repeat faster than a seek takes: move its target along.
      if (seek_.snap || frames < 0)
        seekPicture(std::max(base, seek_.time + frames * frameDuration_));
      else
        stepsAhead_ += frames;
      return;
    }
    if (window_.empty())
      return;
    if (frames > 0) {
      stepsAhead_ += frames;
      takeSteps();
      return;
    }
    stepsAhead_ = 0;
    const size_t shown = shownIndex(position_);
    const auto back = static_cast<size_t>(-static_cast<int64_t>(frames));
    if (shown >= back) {
      moveTo(std::max(base, window_[shown - back].time));
      return;
    }
    // Half a frame before the oldest picture here lies the one before it.
    seekPicture(std::max(base, window_.front().time - (static_cast<double>(back - shown) - 0.5) * frameDuration_));
  }

  double position() const override
  {
    std::lock_guard lock(mutex_);
    if (state_ == PlayerState::Loading)
      return std::max(0.0, wantedPosition_.value_or(0));
    const double time = now();
    return std::clamp(time - passAt(time) * length_, 0.0, length_);
  }

  bool ended() const override
  {
    std::lock_guard lock(mutex_);
    return ended_;
  }

  void setRate(double rate) override
  {
    if (!std::isfinite(rate))
      return;
    std::lock_guard lock(mutex_);
    rate = std::clamp(rate, 0.25, 2.0);
    if (rate == rate_)
      return;
    stopClock();
    rate_ = rate;
    if (playing_ && state_ == PlayerState::Ready)
      startAudio();
  }

  void setVolume(double volume) override
  {
    std::lock_guard lock(mutex_);
    volume_ = volume;
    audio_->setVolume(volume_, muted_);
  }

  void setMuted(bool muted) override
  {
    std::lock_guard lock(mutex_);
    muted_ = muted;
    audio_->setVolume(volume_, muted_);
  }

  bool frame(VideoFrame& out) override
  {
    std::lock_guard lock(mutex_);
    if (state_ != PlayerState::Ready)
      return false;
    if (!seeking_ && !window_.empty()) {
      const double time = now();
      Picture& picture = window_[shownIndex(time)];
      if (!picture.served) {
        picture.served = true;
        framesPresented_++;
      }
      shown_ = picture.frame;
      trim(time);
    }
    if (shown_.serial == 0)
      return false;
    out = shown_;
    return true;
  }

  void setWake(std::function<void()> wake) override
  {
    std::lock_guard lock(mutex_);
    wake_ = wake ? std::make_shared<std::function<void()>>(std::move(wake)) : nullptr;
  }

  PlaybackStats stats() const override
  {
    std::lock_guard lock(mutex_);
    PlaybackStats stats = stats_;
    stats.framesPresented = framesPresented_;
    stats.framesDropped = framesDropped_;
    stats.audioBufferedMs = audio_->bufferedMs();
    return stats;
  }

private:
  using Lock = std::unique_lock<std::mutex>;

  struct Seek {
    uint64_t id = 0;
    double time = 0;
    double base = 0;   // start of the pass
    double lead = 0;   // also decode this much before it
    bool snap = false; // move the playhead to the start of the picture found
    int64_t atUs = 0;
  };

  // ---- time; with mutex_ held, like everything below unless noted

  double now() const
  {
    if (!clockRunning_)
      return position_;
    const double time = clockTime_ + static_cast<double>(nowUs() - clockAtUs_) * 1e-6 * rate_;
    return loop_ ? std::max(position_, time) : std::clamp(time, position_, std::max(position_, end_));
  }

  double passAt(double time) const
  {
    if (length_ <= 0)
      return 0;
    const double pass = std::max(0.0, std::floor((time + 1e-9) / length_));
    // The end belongs to the pass it ends, unless looping carries on there.
    return !loop_ && pass > 0 && time >= end_ - 1e-9 ? pass - 1 : pass;
  }

  void startClock(double time, int64_t atUs)
  {
    clockTime_ = time;
    clockAtUs_ = atUs;
    clockRunning_ = true;
    startDeadlineUs_ = -1;
    timer_->interrupt();
  }

  void stopClock()
  {
    position_ = now();
    clockRunning_ = false;
    startDeadlineUs_ = -1;
  }

  // The picture on screen at `time`: the last one that has begun.
  size_t shownIndex(double time) const
  {
    size_t index = 0;
    while (index + 1 < window_.size() && window_[index + 1].time <= time + kPictureSlackSec)
      index++;
    return index;
  }

  size_t aheadOf(double time) const { return window_.empty() ? 0 : window_.size() - 1 - shownIndex(time); }

  // Lets go of pictures that are no longer needed, so the decoder can use
  // their surfaces again.
  void trim(double time)
  {
    const size_t shown = window_.empty() ? 0 : shownIndex(time);
    for (size_t i = playing_ ? 1 : feedBehind_; i < shown; i++) {
      if (clockRunning_ && !window_.front().served)
        framesDropped_++;
      window_.pop_front();
    }
    if (!feedEnded_ && aheadOf(time) <= feedAhead_ / 2)
      videoWake_.notify_all();
  }

  void moveTo(double time)
  {
    position_ = time;
    ended_ = !loop_ && length_ > 0 && time >= end_ - 1e-6;
    trim(time);
    wakeUi();
  }

  void takeSteps()
  {
    const double passEnd = (passAt(position_) + 1) * length_;
    while (stepsAhead_ > 0 && !seeking_ && !window_.empty()) {
      const size_t next = shownIndex(position_) + 1;
      if (next >= window_.size()) {
        if (feedEnded_)
          stepsAhead_ = 0;
        break;
      }
      if (window_[next].time >= passEnd - 1e-6) {
        stepsAhead_ = 0;
        break;
      }
      stepsAhead_--;
      moveTo(window_[next].time);
    }
    videoWake_.notify_all();
  }

  // ---- requests

  void seekTo(double timeline)
  {
    // A looping timeline has no end to park on.
    timeline = std::clamp(timeline, 0.0, loop_ ? std::max(0.0, length_ - frameDuration_ / 2) : length_);
    const double base = passAt(now()) * length_;
    stopClock();
    stepsAhead_ = 0;
    const double time = base + timeline;
    ended_ = !playing_ && !loop_ && length_ > 0 && timeline >= length_ - 1e-6;
    // Already decoded: nothing to do but move there.
    if (!seeking_ && !window_.empty() && time >= window_.front().time - kPictureSlackSec &&
        (shownIndex(time) + 1 < window_.size() || (feedEnded_ && !loop_))) {
      position_ = time;
      stats_.lastSeekMs = 0;
      trim(time);
      wakeUi();
      return;
    }
    requestSeek({0, time, base, 0, false, nowUs()});
  }

  // Seeks to whichever picture is on screen at `time` and parks on its start.
  // The pictures before it are kept too: one step back is rarely the last.
  void seekPicture(double time)
  {
    const double base = passAt(position_) * length_;
    requestSeek({0, time, base, static_cast<double>(feedBehind_) * frameDuration_, true, nowUs()});
  }

  void requestSeek(Seek seek)
  {
    seek.id = ++seekIds_;
    if (seeking_)
      seek.atUs = seek_.atUs; // counts from the first request still waiting
    seek_ = seek;
    seeking_ = true;
    position_ = seek.time;
    ended_ = false;
    window_.clear();
    feedEnded_ = false;
    feedRestart_ = false;
    stepsAhead_ = 0;
    videoWake_.notify_all();
    timer_->interrupt();
  }

  bool usePlan(const TimelinePlan& wanted)
  {
    TimelinePlan plan;
    try {
      plan = validatePlan(wanted, info_);
    } catch (const std::exception& problem) {
      ff::log(std::string("[media] ignoring an invalid edit: ") + problem.what());
      return false;
    }
    const double length = plan.end();
    const bool track = plan.video != plan_.video || length != length_;
    const bool sound = !sameAudio(plan, plan_);
    plan_ = std::move(plan);
    if (!track && !sound) {
      audio_->setGains(plan_.audio);
      return true;
    }
    if (track) {
      stopClock();
      const double timeline = position_ - passAt(position_) * length_;
      length_ = end_ = length;
      trackChanged_ = true;
      requestSeek({0, std::min(timeline, length), 0, 0, false, nowUs()});
    }
    if (length_ <= 0)
      playing_ = false;
    if (playing_)
      startAudio();
    else
      audio_->halt();
    wakeUi();
    return true;
  }

  // Prepares sound from the playhead on. The clock starts when the device
  // plays its first sample, or with the first picture when there is no sound.
  void startAudio()
  {
    stopClock();
    audioId_ = 0;
    const bool sound = std::any_of(plan_.audio.begin(), plan_.audio.end(),
                                   [](const AudioTrackPlan& track) { return !track.segments.empty(); });
    if (sound && audioLosses_ < kMaxAudioLosses && (loop_ || position_ < end_ - 1e-3)) {
      AudioRun run;
      run.path = path_;
      run.tracks = plan_.audio;
      run.length = length_;
      run.from = position_;
      run.rate = rate_;
      run.loop = loop_;
      run.end = end_;
      audioId_ = audio_->prepare(std::move(run));
    } else {
      audio_->halt();
    }
    startIfReady();
  }

  void startIfReady()
  {
    if (!playing_ || clockRunning_ || seeking_ || state_ != PlayerState::Ready)
      return;
    if (audioId_ == 0) {
      startClock(position_, nowUs());
      return;
    }
    audio_->run(audioId_);
    startDeadlineUs_ = nowUs() + kAudioStartTimeoutUs;
    timer_->interrupt();
  }

  // Any thread, takes the lock.
  void load(const std::string& path, bool open)
  {
    std::lock_guard lock(mutex_);
    audio_->halt();
    path_ = path;
    openRequested_ = open;
    closeRequested_ = true;
    state_ = open ? PlayerState::Loading : PlayerState::Empty;
    error_.clear();
    info_ = {};
    plan_ = {};
    wantedPlan_.reset();
    wantedPosition_.reset();
    window_.clear();
    shown_ = {};
    stats_ = {};
    framesPresented_ = framesDropped_ = 0;
    seeking_ = playing_ = ended_ = clockRunning_ = false;
    feedEnded_ = feedRestart_ = trackChanged_ = false;
    startDeadlineUs_ = -1;
    jumpAt_ = -1;
    position_ = length_ = end_ = 0;
    stepsAhead_ = 0;
    audioId_ = 0;
    seekIds_++;
    videoWake_.notify_all();
    wakeUi();
  }

  // Lets the pacing thread wake the UI; never from within a UI call.
  void wakeUi()
  {
    uiWakes_ = true;
    timer_->interrupt();
  }

  // The callback runs outside the lock: it may take one of the UI's own.
  void sendWake(Lock& lock)
  {
    uiWakes_ = false;
    const auto wake = wake_;
    lock.unlock();
    if (wake)
      (*wake)();
    lock.lock();
  }

  // ---- called by PlaybackAudio, take the lock

  void audioClock(uint64_t id, double time, int64_t atUs)
  {
    std::lock_guard lock(mutex_);
    if (id != audioId_ || !playing_ || seeking_)
      return;
    if (!clockRunning_) {
      startClock(time, atUs);
      return;
    }
    const double expected = clockTime_ + static_cast<double>(atUs - clockAtUs_) * 1e-6 * rate_;
    const double difference = time - expected;
    if (std::abs(difference) > kClockJumpSec) {
      clockTime_ += difference;
      timer_->interrupt();
    } else {
      clockTime_ += difference * kClockSmoothing;
    }
  }

  void audioLost(uint64_t id)
  {
    std::lock_guard lock(mutex_);
    if (id != audioId_ || !playing_)
      return;
    audioLosses_++;
    startAudio();
  }

  void audioUnavailable(uint64_t id, const std::string& reason)
  {
    std::lock_guard lock(mutex_);
    if (id != audioId_)
      return;
    ff::log("[media] playing without sound: " + reason);
    audioId_ = 0;
    startDeadlineUs_ = -1;
    startIfReady();
  }

  // ---- pacing thread

  void pacingThread()
  {
    Lock lock(mutex_);
    double announced = -1; // time of the picture the UI was last told about
    while (!quit_) {
      int64_t until = -1;
      bool due = uiWakes_;
      if (clockRunning_) {
        const double time = now();
        double next = -1;
        if (!loop_ && time >= end_ - 1e-6) {
          stopClock();
          position_ = end_;
          playing_ = false;
          ended_ = true;
          audioId_ = 0;
          audio_->halt();
          due = true;
        } else if (!loop_) {
          next = end_;
        }
        if (!window_.empty()) {
          const size_t shown = shownIndex(time);
          if (window_[shown].time != announced) {
            announced = window_[shown].time;
            due = true;
          }
          if (shown + 1 < window_.size()) {
            const double at = window_[shown + 1].time - kPictureSlackSec;
            next = next < 0 ? at : std::min(next, at);
          }
          trim(time);
        }
        if (clockRunning_ && next >= 0)
          until = clockAtUs_ + static_cast<int64_t>(std::ceil((next - clockTime_) / rate_ * 1e6)) + 50;
      } else {
        announced = -1;
        if (startDeadlineUs_ >= 0 && nowUs() >= startDeadlineUs_) {
          ff::log("[media] the audio device does not respond, playing without sound");
          audioId_ = 0;
          audio_->halt();
          startIfReady();
          continue;
        }
        until = startDeadlineUs_;
      }
      if (due)
        sendWake(lock);
      if (quit_)
        break;
      lock.unlock();
      timer_->wait(until);
      lock.lock();
    }
  }

  // ---- video thread; feed_ is only touched here, without the lock where it
  // decodes

  bool jumpWanted(double time) const
  {
    return jumpAt_ >= 0 && !jumpReady_ &&
           jumpAt_ - time < (playing_ ? kPrepareSec * std::max(1.0, rate_) : kPreparePausedSec);
  }

  // Filled up to the limit, then left alone until half of it is used: the
  // thread wakes up for several pictures at once.
  bool feedWanted() const
  {
    if (state_ != PlayerState::Ready || seeking_)
      return false;
    const double time = now();
    if (!feedEnded_ && aheadOf(time) <= (filling_ ? feedAhead_ - 1 : feedAhead_ / 2))
      return true;
    return jumpWanted(time);
  }

  void videoThread()
  {
    Lock lock(mutex_);
    while (!quit_) {
      if (closeRequested_) {
        closeRequested_ = false;
        const bool open = openRequested_;
        const std::string path = path_;
        const uint64_t id = seekIds_;
        lock.unlock();
        feed_.close();
        MediaInfo info;
        std::string error;
        feed_.setDevice(device_);
        const bool opened = open && feed_.open(path, info, error);
        lock.lock();
        if (open && !closeRequested_ && seekIds_ == id)
          finishOpen(lock, opened, info, error);
      } else if (state_ == PlayerState::Ready && seeking_) {
        runSeek(lock);
      } else if (state_ == PlayerState::Ready && feedRestart_) {
        restartFeed(lock);
      } else if (feedWanted()) {
        fill(lock);
      } else {
        filling_ = false;
        videoWake_.wait(lock, [&] {
          return quit_ || closeRequested_ || (state_ == PlayerState::Ready && (seeking_ || feedRestart_)) ||
                 feedWanted();
        });
      }
    }
  }

  void finishOpen(Lock& lock, bool opened, const MediaInfo& info, const std::string& error)
  {
    const bool play = std::exchange(playing_, false);
    if (!opened) {
      state_ = PlayerState::Error;
      error_ = error;
      sendWake(lock);
      return;
    }
    info_ = info;
    frameDuration_ = feed_.frameDuration();
    feedAhead_ = feed_.picturesAhead();
    feedBehind_ = feed_.picturesBehind();
    updateFeedState();
    state_ = PlayerState::Ready;
    if (!wantedPlan_ || !usePlan(*wantedPlan_))
      usePlan(TimelinePlan::wholeFile(info_));
    double position = std::clamp(wantedPosition_.value_or(0), 0.0, length_);
    if (play && position >= length_ - 1e-6)
      position = 0;
    trackChanged_ = true;
    requestSeek({0, position, 0, 0, false, nowUs()});
    if (play && length_ > 0) {
      playing_ = true;
      audioLosses_ = 0;
      startAudio();
    }
    sendWake(lock);
  }

  void updateFeedState()
  {
    jumpAt_ = feed_.nextJump(loop_);
    jumpReady_ = jumpAt_ < 0 || feed_.jumpPrepared(loop_);
    stats_.framesDecoded = feed_.framesDecoded();
    stats_.hardware = feed_.hardware();
    stats_.decoder = feed_.decoderName();
  }

  void fail(Lock& lock, const std::string& error)
  {
    stopClock();
    audioId_ = 0;
    audio_->halt();
    playing_ = seeking_ = false;
    state_ = PlayerState::Error;
    error_ = error;
    sendWake(lock);
  }

  // Looping was switched off: continue behind the pictures that still count.
  void restartFeed(Lock& lock)
  {
    feedRestart_ = false;
    if (window_.empty())
      return;
    const double next = window_.back().time + frameDuration_;
    if (next >= end_ - kPictureSlackSec) {
      feedEnded_ = true;
      jumpAt_ = -1;
      return;
    }
    const double base = end_ - length_;
    const uint64_t id = seekIds_;
    lock.unlock();
    feed_.seek(next, base);
    lock.lock();
    if (seekIds_ == id)
      updateFeedState();
  }

  void runSeek(Lock& lock)
  {
    if (trackChanged_) {
      trackChanged_ = false;
      feed_.setTrack(timelinePieces(plan_.video, 0, length_), length_);
    }
    const Seek seek = seek_;
    const bool loop = loop_;
    lagSeekTime_ = -1;
    lock.unlock();
    const int64_t begunUs = nowUs();
    feed_.seek(seek.time, seek.base, seek.lead);
    const auto publish = [&](VideoFrame frame) {
      shown_ = std::move(frame);
      shownAtUs_ = nowUs();
      sendWake(lock);
    };
    std::vector<Picture> found;
    for (bool complete = false; !complete;) {
      Picture picture;
      const VideoFeed::Result result = feed_.step(loop, picture);
      const bool arrived = result == VideoFeed::Result::Picture;
      if (arrived) {
        // With a lead, the wanted picture is only known once a later one came.
        complete = seek.lead <= 0 || picture.time > seek.time + kPictureSlackSec;
        found.push_back(std::move(picture));
      } else if (result == VideoFeed::Result::End) {
        complete = true;
      }
      lock.lock();
      if (quit_ || closeRequested_)
        return;
      const bool overtaken = seek_.id != seek.id;
      if (result == VideoFeed::Result::Error) {
        if (!overtaken)
          fail(lock, feed_.error());
        return;
      }
      const bool slow = nowUs() - std::max(shownAtUs_, seek.atUs) > kInterimUs;
      if (!complete) {
        // A target further on is reached from here without starting over. For
        // one further back, this seek is worth finishing only if it is quick.
        const bool leave =
            overtaken && (trackChanged_ || seek_.time >= seek.time || nowUs() - begunUs > kFinishOvertakenUs);
        if (slow && !trackChanged_ && feed_.lastSkipped(picture))
          publish(std::move(picture.frame));
        if (leave)
          return;
        lock.unlock();
      } else if (overtaken) {
        if (!found.empty() && !trackChanged_)
          publish(std::move(found.back().frame));
        return;
      }
    }
    seeking_ = false;
    feedEnded_ = feed_.atEnd(loop_);
    if (found.empty()) // nothing in this plan to show
      found.push_back(feed_.blankAt(seek.time));
    window_.assign(std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
    if (seek.snap)
      position_ = std::max(seek.base, window_[shownIndex(seek.time)].time);
    ended_ = !playing_ && !loop_ && length_ > 0 && position_ >= end_ - 1e-6;
    stats_.lastSeekMs = static_cast<double>(nowUs() - seek.atUs) / 1000;
    shownAtUs_ = 0;
    filling_ = true;
    updateFeedState();
    startIfReady();
    takeSteps();
    sendWake(lock);
  }

  void fill(Lock& lock)
  {
    const double time = now();
    const size_t ahead = aheadOf(time);
    const double base = passAt(time) * length_;
    const bool loop = loop_;
    const uint64_t id = seekIds_;
    const bool jump = jumpWanted(time) && (feedEnded_ || ahead >= feedAhead_ / 2);
    // Too slow to decode every picture: carry on at the playhead. Not more
    // often than it can help.
    const bool lagging = !jump && clockRunning_ && !window_.empty() && time - window_.back().time > kMaxLagSec &&
                         (lagSeekTime_ < 0 || time - lagSeekTime_ > kMaxLagSec);
    if (lagging)
      lagSeekTime_ = time;
    filling_ = true;
    lock.unlock();
    Picture picture;
    VideoFeed::Result result = VideoFeed::Result::Again;
    if (jump) {
      feed_.prepareJump(loop);
    } else {
      if (lagging)
        feed_.seek(time + 0.1 * rate_, base);
      result = feed_.step(loop, picture);
    }
    lock.lock();
    if (seekIds_ != id || closeRequested_ || feedRestart_)
      return;
    if (result == VideoFeed::Result::Error) {
      fail(lock, feed_.error());
      return;
    }
    if (result == VideoFeed::Result::Picture && (loop_ || picture.time < end_ - 1e-6)) {
      if (lagSeekTime_ >= 0 && !window_.empty())
        framesDropped_ += static_cast<uint64_t>(
            std::max(0.0, std::round((picture.time - window_.back().time) / frameDuration_) - 1));
      window_.push_back(std::move(picture));
      // The pacing thread was waiting without a next picture to wait for.
      if (clockRunning_ && aheadOf(now()) <= 1)
        timer_->interrupt();
    }
    feedEnded_ = feed_.atEnd(loop_);
    updateFeedState();
    if (stepsAhead_ > 0)
      takeSteps();
    if (feedEnded_ || aheadOf(now()) >= feedAhead_)
      filling_ = false;
  }

  // ---- state

  mutable std::mutex mutex_;
  std::condition_variable videoWake_;
  std::unique_ptr<WaitTimer> timer_; // the pacing thread sleeps on it
  std::shared_ptr<std::function<void()>> wake_;
  bool uiWakes_ = false;
  bool quit_ = false;

  ff::BufferRef device_;
  std::string path_;
  bool openRequested_ = false;
  bool closeRequested_ = false;
  PlayerState state_ = PlayerState::Empty;
  std::string error_;
  MediaInfo info_;
  TimelinePlan plan_;
  std::optional<TimelinePlan> wantedPlan_; // asked for while loading
  std::optional<double> wantedPosition_;

  double length_ = 0;
  double end_ = 0; // where playback stops when not looping
  bool loop_ = false;
  bool playing_ = false;
  bool ended_ = false;
  double rate_ = 1;
  double volume_ = 1;
  bool muted_ = false;

  double position_ = 0; // while the clock stands still; its lower bound while it runs
  bool clockRunning_ = false;
  double clockTime_ = 0;
  int64_t clockAtUs_ = 0;
  int64_t startDeadlineUs_ = -1; // the audio device must have started by then
  uint64_t audioId_ = 0;         // 0: the system clock leads
  int audioLosses_ = 0;

  bool seeking_ = false;
  Seek seek_;
  uint64_t seekIds_ = 0;
  int stepsAhead_ = 0; // steps still waiting for pictures

  std::deque<Picture> window_; // decoded pictures around the playhead
  VideoFrame shown_;
  int64_t shownAtUs_ = 0;
  bool trackChanged_ = false;
  bool feedRestart_ = false;
  bool feedEnded_ = false;
  bool filling_ = false;
  size_t feedAhead_ = 6;
  size_t feedBehind_ = 4;
  double frameDuration_ = 1.0 / 60;
  double jumpAt_ = -1;
  bool jumpReady_ = true;
  double lagSeekTime_ = -1;
  PlaybackStats stats_;
  uint64_t framesPresented_ = 0;
  uint64_t framesDropped_ = 0;

  VideoFeed feed_;
  std::unique_ptr<PlaybackAudio> audio_;
  std::thread video_;
  std::thread pacing_;
};

} // namespace

std::unique_ptr<Player> createPlayer(const GpuContext& gpu, AudioOutputFactory outputs)
{
  return std::make_unique<PlayerImpl>(gpu, std::move(outputs));
}

std::unique_ptr<Player> Player::create(const GpuContext& gpu) { return createPlayer(gpu, createAudioOutput); }

} // namespace shard::media
