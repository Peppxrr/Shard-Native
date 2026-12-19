#include "record/recorder.h"

#include "log.h"
#include "media/clock.h"
#include "priority_task.h"
#include "record/media_file.h"
#include "record/mp4_writer.h"
#include "record/recorder_limits.h"
#include "replay/bitstream.h"
#include "replay_timing.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace shard {

using namespace std::chrono;

namespace {

constexpr int64_t kPacketOverhead = 256; // see PacketStore::kPacketOverhead
// A repeated start failure (automatic recording retries twice a second) is
// shown once per period.
constexpr int64_t kRepeatErrorUs = 30000000;
// After stop(): how long frames captured before it may still take to arrive.
constexpr int kStopWaitMs = 1500;

int64_t cost(const EncodedPacket& packet)
{
  return static_cast<int64_t>(packet.buffer.size) + kPacketOverhead;
}

} // namespace

RecorderLimits& recorderLimits()
{
  static RecorderLimits limits;
  return limits;
}

struct Recorder::Impl final : PacketSink {
  Impl(PacketSource& source, Config& config, Events& events) : source(source), config(config), events(events) {}

  bool start(); // lifecycle held
  void requestStop();
  bool waitInactive(int timeoutMs);
  void reportStartFailure(const char* code, const std::string& message);

  void onPacket(const EncodedPacket& packet) override;
  void onSessionFailed(const std::string& message) override;

  void writerThread();
  bool writeBatch(std::vector<EncodedPacket>& batch, std::string& error);
  bool beginFile(const EncodedPacket& keyframe, std::string& error);
  bool fitToStop(EncodedPacket& packet, int64_t stopUs);
  void conclude(const std::string& error);

  PacketSource& source;
  Config& config;
  Events& events;
  std::atomic<const LagSource*> lag{nullptr};

  // Serializes start/stop between RPC and the auto-record thread. The writer
  // thread never takes it, so waiting for the writer under it is safe.
  std::recursive_mutex lifecycle;
  std::thread writer;
  std::string lastStartError;
  int64_t lastStartErrorUs = 0;

  // Guards everything the callbacks and the writer thread share.
  mutable std::mutex mutex;
  std::condition_variable wake;     // packets, stop or failure
  std::condition_variable finished; // active became false
  bool active = false;              // until the file is finalized
  std::string path;
  bool accepting = false;
  std::vector<EncodedPacket> queue;
  int64_t queuedBytes = 0; // queued or being written
  bool dropping = false; // until a keyframe fits again
  bool av1 = false;      // keyframes are recognised from the bitstream
  uint64_t droppedVideo = 0;
  uint64_t droppedAudio = 0;
  int64_t stopAtUs = 0; // media clock of stop(), 0 while recording
  int64_t lastArrivalUs = 0; // of any packet
  Interruption interruption = Interruption::None;
  int64_t interruptedUs = 0;
  std::string sessionError;

  // Writer thread only (set up before it starts).
  MediaFormat format;
  std::unique_ptr<Mp4Writer> file;
  std::vector<EncodedPacket> heldAudio; // until the first keyframe sets the origin
  int64_t originUs = 0;
  int64_t writtenUs = 0; // end of the written video
  bool videoEnded = false; // a frame at or after the stop time was reached
};

Recorder::Recorder(PacketSource& source, Config& config, Events& events)
    : impl_(std::make_unique<Impl>(source, config, events))
{
}

Recorder::~Recorder()
{
  stop();
  if (impl_->writer.joinable())
    impl_->writer.join();
}

bool Recorder::start()
{
  auto lock = lockLifecycle();
  return impl_->start();
}

void Recorder::stop()
{
  auto lock = lockLifecycle();
  {
    std::lock_guard<std::mutex> state(impl_->mutex);
    impl_->interruption = Interruption::None;
  }
  impl_->requestStop();
}

void Recorder::Impl::requestStop()
{
  {
    std::lock_guard<std::mutex> state(mutex);
    if (!active || stopAtUs)
      return;
    stopAtUs = mediaNowUs();
  }
  wake.notify_all();
}

void Recorder::stopAndWait(int timeoutMs)
{
  auto lock = lockLifecycle();
  stop();
  impl_->waitInactive(timeoutMs);
}

std::unique_lock<std::recursive_mutex> Recorder::lockLifecycle()
{
  return std::unique_lock(impl_->lifecycle);
}

bool Recorder::prepareVideoReset()
{
  auto lock = lockLifecycle();
  {
    std::lock_guard<std::mutex> state(impl_->mutex);
    if (impl_->active && !impl_->stopAtUs) {
      impl_->interruption = Interruption::Reset;
      impl_->interruptedUs = mediaNowUs();
    }
  }
  impl_->requestStop();
  impl_->waitInactive(10000);
  if (active())
    return false;
  if (impl_->writer.joinable())
    impl_->writer.join();
  return true;
}

bool Recorder::active() const
{
  std::lock_guard<std::mutex> state(impl_->mutex);
  return impl_->active;
}

bool Recorder::recording() const
{
  std::lock_guard<std::mutex> state(impl_->mutex);
  return impl_->active && !impl_->stopAtUs;
}

Recorder::Interruption Recorder::interruption() const
{
  constexpr int64_t kForgetUs = 60'000'000;
  std::lock_guard<std::mutex> state(impl_->mutex);
  return mediaNowUs() - impl_->interruptedUs < kForgetUs ? impl_->interruption : Interruption::None;
}

std::string Recorder::currentPath() const
{
  std::lock_guard<std::mutex> state(impl_->mutex);
  return impl_->active ? impl_->path : std::string();
}

void Recorder::setLagSource(const LagSource* lag)
{
  impl_->lag.store(lag);
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool Recorder::Impl::waitInactive(int timeoutMs)
{
  std::unique_lock<std::mutex> state(mutex);
  return finished.wait_for(state, milliseconds(timeoutMs), [&] { return !active; });
}

void Recorder::Impl::reportStartFailure(const char* code, const std::string& message)
{
  logFormat("[recording][warn] refused: %s", message.c_str());
  const int64_t now = mediaNowUs();
  if (message == lastStartError && now - lastStartErrorUs < kRepeatErrorUs)
    return;
  lastStartError = message;
  lastStartErrorUs = now;
  events.emit("error", {{"code", code}, {"message", message}});
}

bool Recorder::Impl::start()
{
  bool finishing = false;
  {
    std::lock_guard<std::mutex> state(mutex);
    if (active && !stopAtUs && sessionError.empty() && accepting)
      return true;
    finishing = active;
  }
  // A stopped recording is still being finalized, for example when settings
  // change and the caller stops and starts in a row. Finish it first, so its
  // "inactive" event cannot follow the new recording's "active" one.
  if (finishing && !waitInactive(10000)) {
    logLine("[recording][warn] refused: the previous recording is still being written");
    return false;
  }
  if (writer.joinable())
    writer.join();

  const std::string dir = config.read(&Config::recordingsDir);
  if (!interactiveUserCanWrite(dir.c_str())) {
    reportStartFailure("STORAGE_DENIED", "Your Windows account can't write to the recordings folder: " + dir);
    return false;
  }
  std::string error;
  const std::string target = newCapturePath(dir, "recording", error);
  if (target.empty()) {
    reportStartFailure("STORAGE_DENIED", "Recording could not start: " + error);
    return false;
  }
  std::error_code ec;
  const auto space = std::filesystem::space(pathFromUtf8(dir), ec);
  if (!ec && space.available < recorderLimits().minFreeBytes) {
    reportStartFailure("STORAGE_FULL", "Recording could not start: the disk is full (" + dir + ")");
    return false;
  }
  // The file itself is opened by the writer once the first keyframe defines
  // the timeline; find out now whether that can work.
  if (const auto probe = createMediaFile(target, error); !probe || !probe->close()) {
    reportStartFailure("STORAGE_DENIED", "Recording could not start: " + error + " (" + target + ")");
    return false;
  }

  {
    std::lock_guard<std::mutex> state(mutex);
    queue.clear();
    queuedBytes = 0;
    dropping = false;
    droppedVideo = droppedAudio = 0;
    stopAtUs = 0;
    lastArrivalUs = 0;
    sessionError.clear();
    path = target;
    accepting = true;
  }
  heldAudio.clear();
  originUs = writtenUs = 0;
  videoEnded = false;
  format = {};
  if (!source.attach(*this, format, error)) {
    {
      std::lock_guard<std::mutex> state(mutex);
      accepting = false;
      queue.clear();
      queuedBytes = 0;
    }
    removeFile(target);
    logFormat("[encoder] recording could not start: %s", error.c_str());
    reportStartFailure("ENCODER_FAIL", "No supported video encoder could start recording");
    return false;
  }
  lastStartError.clear();
  logFormat("[encoder] recording using %s", format.video.encoderId.c_str());
  {
    std::lock_guard<std::mutex> state(mutex);
    active = true;
    interruption = Interruption::None;
    av1 = format.video.codec == "av1";
  }
  // Before the writer runs, so a file that fails at once still reports
  // "active" first.
  events.emit("recording.state", {{"active", true}, {"path", target}});
  writer = std::thread([this] { writerThread(); });
  return true;
}

// ---------------------------------------------------------------------------
// Packets
// ---------------------------------------------------------------------------

void Recorder::Impl::onPacket(const EncodedPacket& packet)
{
  {
    std::lock_guard<std::mutex> state(mutex);
    if (!accepting)
      return;
    const RecorderLimits& limits = recorderLimits();
    // Audio alone brings dozens of packets a second. After a long silence the
    // PC was asleep, and the file would hold hours of one frozen picture: it
    // ends with what came before.
    const int64_t now = mediaNowUs();
    const int64_t previousUs = std::exchange(lastArrivalUs, now);
    if (previousUs && !stopAtUs && now - previousUs > limits.pauseUs) {
      accepting = false;
      stopAtUs = previousUs;
      interruption = Interruption::Pause;
      interruptedUs = now;
      wake.notify_one();
      return;
    }
    const int64_t size = cost(packet);
    if (packet.kind == EncodedPacket::Kind::Video) {
      // The disk cannot keep up. Whole groups of frames are left out, from
      // here to the next keyframe that fits, so everything that is written
      // stays decodable; the last picture before the gap just lasts longer.
      // Half of the queue must be free again, or each keyframe would let only
      // a few frames through.
      const auto keyframe = [&] {
        return av1 ? bitstream::av1KeyFrame(packet.buffer.data.get(), packet.buffer.size) : packet.keyframe;
      };
      if (dropping ? !keyframe() || queuedBytes + size > limits.queueBytes / 2
                   : queuedBytes + size > limits.queueBytes) {
        dropping = true;
        ++droppedVideo;
        return;
      }
      dropping = false;
    } else if (queuedBytes + size > limits.queueBytes + limits.audioReserveBytes) {
      ++droppedAudio;
      return;
    }
    queue.push_back(packet);
    queuedBytes += size;
  }
  wake.notify_one();
}

void Recorder::Impl::onSessionFailed(const std::string& message)
{
  {
    std::lock_guard<std::mutex> state(mutex);
    sessionError = message.empty() ? "unknown error" : message;
  }
  wake.notify_all();
}

// ---------------------------------------------------------------------------
// Writer thread
// ---------------------------------------------------------------------------

void Recorder::Impl::writerThread()
{
  std::string error;
  try {
    std::vector<EncodedPacket> batch;
    bool slowDiskReported = false;
    for (bool draining = false; !draining;) {
      int64_t stopAt = 0;
      {
        std::unique_lock<std::mutex> state(mutex);
        wake.wait(state, [&] { return !queue.empty() || !sessionError.empty() || stopAtUs; });
        stopAt = stopAtUs;
      }
      // What was captured before stop() may still be inside the encoders. The
      // wait happens here so that stop() returns at once; packets queue up
      // meanwhile. After a failed session it ends immediately.
      if (stopAt && !source.waitDelivered(stopAt, kStopWaitMs))
        logLine("[recording][warn] the encoder did not deliver everything captured before the stop");
      bool slowDisk = false;
      uint64_t lostVideo = 0;
      {
        std::lock_guard<std::mutex> state(mutex);
        draining = stopAt || !sessionError.empty();
        if (draining)
          accepting = false;
        batch.swap(queue);
        slowDisk = droppedVideo > 0 || droppedAudio > 0;
        lostVideo = droppedVideo;
      }
      if (!writeBatch(batch, error))
        break;
      if (slowDisk && !slowDiskReported) {
        slowDiskReported = true;
        logFormat("[recording][warn] disk too slow, dropped_video_packets=%llu so far",
                  static_cast<unsigned long long>(lostVideo));
        events.emit("error", {{"code", "STORAGE_SLOW"},
                              {"message", "The recordings drive is too slow; parts of this recording are missing"}});
      }
    }
  } catch (const std::exception& exception) {
    error = exception.what();
  } catch (...) {
    error = "unknown error";
  }
  conclude(error);
}

bool Recorder::Impl::beginFile(const EncodedPacket& keyframe, std::string& error)
{
  // Zero is the first frame's decode time, so no timestamp is negative and
  // the player's clock starts with the recording.
  originUs = keyframe.dtsUs;
  file = Mp4Writer::create();
  if (!file->open(path, format, Mp4Writer::Mode::Fragmented, originUs, error) || !file->write(keyframe, error))
    return false;
  for (const auto& audio : heldAudio)
    if (audio.dtsUs >= originUs && !file->write(audio, error))
      return false;
  heldAudio.clear();
  heldAudio.shrink_to_fit();
  return true;
}

// Ends both streams at the stop time. False when `packet` lies after it.
bool Recorder::Impl::fitToStop(EncodedPacket& packet, int64_t stopUs)
{
  const int64_t end = replayRescale(stopUs, 1000000, packet.timebaseDen);
  if (packet.kind == EncodedPacket::Kind::Video) {
    // A later frame can precede earlier B-frames that refer to it. Without it
    // they are undecodable, so the video ends at the first such frame.
    videoEnded = videoEnded || packet.pts >= end;
    return !videoEnded;
  }
  if (packet.pts >= end)
    return false;
  packet.duration = static_cast<int32_t>(std::min<int64_t>(packet.duration, end - packet.pts));
  return true;
}

bool Recorder::Impl::writeBatch(std::vector<EncodedPacket>& batch, std::string& error)
{
  int64_t endUs = 0;
  {
    std::lock_guard<std::mutex> state(mutex);
    endUs = stopAtUs;
  }
  for (auto& packet : batch) {
    const bool video = packet.kind == EncodedPacket::Kind::Video;
    bool ok = true;
    if (endUs && !fitToStop(packet, endUs)) {
      // Captured after stop().
    } else if (file) {
      ok = packet.dtsUs < originUs || file->write(packet, error);
    } else if (!video) {
      heldAudio.push_back(packet);
    } else if (bitstream::isEntryPoint(format.video.codec, packet)) {
      ok = beginFile(packet, error);
    }
    if (ok && file && video)
      writtenUs = std::max(writtenUs, packet.dtsUs + 1000000LL * packet.duration / packet.timebaseDen);
    const int64_t size = cost(packet);
    packet.buffer = {};
    {
      std::lock_guard<std::mutex> state(mutex);
      queuedBytes -= size;
    }
    if (!ok)
      return false;
  }
  batch.clear();
  return true;
}

void Recorder::Impl::conclude(const std::string& writeError)
{
  {
    std::lock_guard<std::mutex> state(mutex);
    accepting = false;
  }
  source.detach(*this); // no callback runs after this

  std::string target;
  std::string encoderError;
  uint64_t lostVideo = 0;
  uint64_t lostAudio = 0;
  {
    std::lock_guard<std::mutex> state(mutex);
    target = path;
    encoderError = sessionError;
    if (!sessionError.empty() && !stopAtUs) {
      interruption = Interruption::Reset;
      interruptedUs = mediaNowUs();
    }
    lostVideo = droppedVideo;
    lostAudio = droppedAudio;
    queue.clear();
    queuedBytes = 0;
  }

  std::string error = writeError;
  bool playable = file != nullptr;
  if (file && error.empty())
    file->finish(error);
  file.reset();
  heldAudio.clear();
  if (!error.empty())
    // Typically a full disk: keep every fragment that was completely written.
    playable = trimToLastFragment(target);
  if (!playable)
    removeFile(target);
  logFormat("[recording][info] finished %s playable=%s dropped_video_packets=%llu dropped_audio_packets=%llu%s%s",
            target.c_str(), playable ? "true" : "false", static_cast<unsigned long long>(lostVideo),
            static_cast<unsigned long long>(lostAudio), error.empty() ? "" : " error=", error.c_str());

  if (!error.empty())
    events.emit("error", {{"code", "STORAGE_FAILED"}, {"message", "Recording stopped: " + error}});
  else if (!encoderError.empty())
    events.emit("error", {{"code", "ENCODER_FAIL"}, {"message", "Recording stopped: the video encoder failed"}});

  // The app imports the file it is given here; an empty path means there is
  // nothing to import.
  nlohmann::json state = {{"active", false}, {"path", playable ? target : std::string()}};
  if (const LagSource* history = playable ? lag.load() : nullptr) {
    nlohmann::json info = history->lagJson(originUs, writtenUs);
    if (!info.is_null())
      state["lag"] = std::move(info);
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    active = false;
  }
  events.emit("recording.state", state);
  finished.notify_all();
}

} // namespace shard
