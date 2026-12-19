#include "replay/replay_ring.h"

#include "log.h"
#include "media/clock.h"
#include "priority_task.h"
#include "record/media_file.h"
#include "record/mp4_writer.h"
#include "replay/clip.h"
#include "replay/packet_store.h"
#include "replay_timing.h"
#include "save_queue.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace shard {

using namespace std::chrono;

namespace {

// Automatic restarts after a failure start here and double up to the cap, so
// an unavailable encoder is not probed on every watchdog tick.
constexpr int64_t kFirstRetryUs = 2000000;
constexpr int64_t kMaxRetryUs = 60000000;
// A session that ran this long was healthy; its failure is a new incident.
constexpr int64_t kHealthyUs = 60000000;

struct SaveRequest {
  uint64_t id = 0;
  int durationSec = 0;
  int64_t endUs = 0; // media clock at the hotkey/RPC
  std::string dir;   // clips folder at that moment
};

struct SavedClip {
  std::string path;
  double seconds = 0;
  int64_t startUs = 0;
  int64_t endUs = 0;
};

} // namespace

struct ReplayRing::Impl final : PacketSink {
  Impl(PacketSource& source, Config& config, Events& events) : source(source), config(config), events(events)
  {
    stopDelaySeconds.store(config.game.graceSeconds);
  }

  // ---- lifecycle (lifecycleMutex held) ----
  bool startLocked(bool automatic);
  void stopLocked();
  void recoverLocked();
  void scheduleRetryLocked();
  ReplayLimits limits() const;

  // ---- packets (encoder and audio threads) ----
  void onPacket(const EncodedPacket& packet) override;
  void onSessionFailed(const std::string& message) override;

  // ---- saving (worker thread) ----
  void saveWorker();
  void runSave(const SaveRequest& request);
  std::optional<ClipPlan> waitAndPlan(const SaveRequest& request);
  bool writeClip(const ClipPlan& plan, const std::string& path, std::string& error);

  PacketSource& source;
  Config& config;
  Events& events;
  std::atomic<const LagSource*> lag{nullptr};

  std::mutex lifecycleMutex; // start/stop/restart from RPC, watchdog and main
  ReplayActivityGrace grace;
  std::atomic<int> stopDelaySeconds{15};
  std::atomic<bool> active{false};
  std::atomic<bool> muxing{false};
  std::atomic<int64_t> sessionStartUs{0};
  // Automatic restarts: next attempt, the delay after it, and whether this
  // series of failures was already shown to the user.
  int64_t retryAtUs = 0;
  int64_t retryDelayUs = kFirstRetryUs;
  bool deathNoted = false;
  std::atomic<bool> reported{false};

  // Never held across file access, events or the packet source.
  mutable std::mutex ringMutex;
  bool loggedBadTimestamps = false; // under ringMutex
  std::condition_variable packetCv;
  int waiters = 0;
  bool collecting = false;
  bool failed = false; // the session died; what was buffered stays saveable
  std::optional<MediaFormat> format;
  std::vector<EncodedPacket> early; // delivered before attach() returned
  PacketStore store;

  SaveQueue<SaveRequest> saves; // accepted only between start and stop
  std::thread worker;
};

ReplayRing::ReplayRing(PacketSource& source, Config& config, Events& events)
    : impl_(std::make_unique<Impl>(source, config, events))
{
}

ReplayRing::~ReplayRing()
{
  stop();
}

bool ReplayRing::start()
{
  std::lock_guard<std::mutex> lock(impl_->lifecycleMutex);
  return impl_->startLocked(false);
}

void ReplayRing::stop()
{
  std::lock_guard<std::mutex> lock(impl_->lifecycleMutex);
  impl_->stopLocked();
}

void ReplayRing::restart()
{
  std::lock_guard<std::mutex> lock(impl_->lifecycleMutex);
  impl_->stopLocked();
  impl_->startLocked(false);
}

void ReplayRing::setStopDelay(int seconds)
{
  impl_->stopDelaySeconds.store(seconds);
}

void ReplayRing::setCaptureActive(bool captureActive)
{
  auto& self = *impl_;
  std::lock_guard<std::mutex> lock(self.lifecycleMutex);
  if (captureActive)
    self.recoverLocked(); // buffer again, or replace a session that died
  const auto graceMs = static_cast<uint64_t>(std::max(0, self.stopDelaySeconds.load())) * 1000;
  const auto nowMs = static_cast<uint64_t>(mediaNowUs() / 1000);
  if (self.grace.shouldStop(captureActive, self.active.load(), nowMs, graceMs)) {
    logFormat("[replay-ring][info] action=stop reason=capture_inactive grace_ms=%llu history_cleared=true",
              static_cast<unsigned long long>(graceMs));
    self.stopLocked();
  }
}

uint64_t ReplayRing::save(int durationSec)
{
  auto& self = *impl_;
  SaveRequest request;
  request.durationSec = std::max(0, durationSec);
  request.endUs = mediaNowUs();
  request.dir = self.config.read(&Config::clipsDir);
  // Accepted only while the ring is active and its worker runs; a rejected
  // request is never queued. "clip.queued" is emitted inside the queue's lock,
  // before the worker can report this request's result.
  const uint64_t id = self.saves.submit(request, [&](const SaveRequest& queued, size_t depth) {
    logFormat("save: queued request=%llu %d at %lld (depth %zu)", static_cast<unsigned long long>(queued.id),
              queued.durationSec, static_cast<long long>(queued.endUs), depth);
    self.events.emit("clip.queued", {{"request", queued.id}, {"requestedSec", queued.durationSec}, {"depth", depth}});
  });
  if (!id)
    logFormat("save: REJECTED %d (replay buffer not running)", durationSec);
  return id;
}

void ReplayRing::updateCaps()
{
  std::lock_guard<std::mutex> lock(impl_->ringMutex);
  impl_->store.setLimits(impl_->limits());
}

void ReplayRing::getStats(int& secondsBuffered, double& mbUsed) const
{
  secondsBuffered = 0;
  mbUsed = 0;
  std::lock_guard<std::mutex> lock(impl_->ringMutex);
  const PacketStore& store = impl_->store;
  if (store.empty())
    return;
  const int measured = static_cast<int>(std::llround((store.latestUs() - store.firstUs()) / 1000000.0));
  secondsBuffered = std::min(impl_->config.replay.maxSeconds, measured);
  mbUsed = static_cast<double>(store.bytes()) / (1024.0 * 1024.0);
}

bool ReplayRing::active() const
{
  return impl_->active.load();
}

bool ReplayRing::muxing() const
{
  return impl_->muxing.load();
}

void ReplayRing::setLagSource(const LagSource* lag)
{
  impl_->lag.store(lag);
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

ReplayLimits ReplayRing::Impl::limits() const
{
  return {static_cast<int64_t>(config.replay.maxSeconds) * 1000000, static_cast<int64_t>(config.replay.maxMb) * 1024 * 1024};
}

bool ReplayRing::Impl::startLocked(bool automatic)
{
  if (active.load()) {
    bool dead = false;
    {
      std::lock_guard<std::mutex> lock(ringMutex);
      dead = failed;
    }
    if (!dead)
      return true;
    stopLocked();
  }
  grace.reset();
  if (!automatic)
    reported.store(false);

  {
    std::lock_guard<std::mutex> lock(ringMutex);
    store.clear();
    early.clear();
    format.reset();
    failed = false;
    collecting = true;
  }
  // Packets can arrive before attach() returns the format that says how many
  // tracks there are and how to recognise keyframes; onPacket parks them.
  MediaFormat attached;
  std::string error;
  sessionStartUs.store(mediaNowUs());
  if (!source.attach(*this, attached, error)) {
    {
      std::lock_guard<std::mutex> lock(ringMutex);
      collecting = false;
      early.clear();
    }
    logFormat("[encoder] replay ring could not start: %s", error.c_str());
    scheduleRetryLocked();
    if (!reported.exchange(true))
      events.emit("error",
                  {{"code", "ENCODER_FAIL"}, {"message", "No supported video encoder could start the replay ring"}});
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(ringMutex);
    store.reset(attached.video.codec, attached.audio.size(), limits());
    format = std::move(attached);
    for (const auto& packet : early)
      store.push(packet);
    early.clear();
    early.shrink_to_fit();
  }
  logFormat("[encoder] replay ring using %s", format->video.encoderId.c_str());
  deathNoted = false;
  saves.begin();
  worker = std::thread([this] { saveWorker(); });
  active.store(true);
  saves.accept();
  return true;
}

void ReplayRing::Impl::stopLocked()
{
  // Stops acceptance and lets the worker finish every accepted request, with
  // packets still arriving, before the session is released.
  saves.close();
  if (worker.joinable())
    worker.join();
  if (!active.load())
    return;
  source.detach(*this);
  std::vector<PacketQueue> history; // freed outside the lock
  bool healthy = mediaNowUs() - sessionStartUs.load() >= kHealthyUs;
  {
    std::lock_guard<std::mutex> lock(ringMutex);
    healthy = healthy && !failed;
    collecting = false;
    history = store.clear();
    format.reset();
  }
  active.store(false);
  if (healthy) { // a later failure is a new incident
    reported.store(false);
    retryDelayUs = kFirstRetryUs;
    retryAtUs = 0;
  }
}

void ReplayRing::Impl::scheduleRetryLocked()
{
  retryAtUs = mediaNowUs() + retryDelayUs;
  retryDelayUs = std::min(retryDelayUs * 2, kMaxRetryUs);
}

// Called while something is being captured: start an idle ring, and replace a
// session that died. libobs left the old ring attached to a dead encoder until
// the next settings change, with a buffer that silently stopped advancing.
void ReplayRing::Impl::recoverLocked()
{
  if (active.load()) {
    {
      std::lock_guard<std::mutex> lock(ringMutex);
      if (!failed)
        return;
    }
    if (!deathNoted) {
      // Give the driver a moment, and the user time to save what is buffered.
      deathNoted = true;
      if (mediaNowUs() - sessionStartUs.load() >= kHealthyUs)
        retryDelayUs = kFirstRetryUs;
      scheduleRetryLocked();
    }
    if (mediaNowUs() < retryAtUs)
      return;
    logLine("[replay-ring][info] action=restart reason=encoder_failed history_cleared=true");
    stopLocked();
  } else if (mediaNowUs() < retryAtUs) {
    return;
  }
  startLocked(true);
}

// ---------------------------------------------------------------------------
// Packets
// ---------------------------------------------------------------------------

void ReplayRing::Impl::onPacket(const EncodedPacket& packet)
{
  std::lock_guard<std::mutex> lock(ringMutex);
  if (!collecting)
    return;
  if (!format) {
    early.push_back(packet);
    return;
  }
  // A frame shown long after it is decoded means the encoder's timestamps are
  // broken; say so once with the values, the muxer will skip it.
  if (packet.kind == EncodedPacket::Kind::Video && !loggedBadTimestamps &&
      (packet.pts < packet.dts || packet.pts - packet.dts > static_cast<int64_t>(packet.timebaseDen) * 10)) {
    loggedBadTimestamps = true;
    logFormat("[replay-ring][warn] video packet with odd timestamps pts=%lld dts=%lld timebase=1/%d",
              static_cast<long long>(packet.pts), static_cast<long long>(packet.dts), packet.timebaseDen);
  }
  store.push(packet);
  if (waiters)
    packetCv.notify_all();
}

void ReplayRing::Impl::onSessionFailed(const std::string& message)
{
  {
    std::lock_guard<std::mutex> lock(ringMutex);
    failed = true;
  }
  packetCv.notify_all(); // waiting saves finish with what is buffered
  logFormat("[replay-ring][warn] encode session failed: %s", message.c_str());
  const bool wasHealthy = mediaNowUs() - sessionStartUs.load() >= kHealthyUs;
  if (!reported.exchange(true) || wasHealthy)
    events.emit("error", {{"code", "ENCODER_FAIL"}, {"message", "Replay ring encoder failed"}});
}

// ---------------------------------------------------------------------------
// Save worker (serialized)
// ---------------------------------------------------------------------------

void ReplayRing::Impl::saveWorker()
{
  while (const auto next = saves.next()) {
    if (!active.load() || muxing.load()) {
      // Defensive: stopLocked() drains accepted requests while the ring is
      // still active. Still end the request without a user-facing error.
      logFormat("save: DROPPED request (active=%d muxing=%d)", active.load() ? 1 : 0, muxing.load() ? 1 : 0);
      events.emit("clip.dropped", {{"request", next->id}});
      continue;
    }
    // Every accepted request ends with exactly one event, whatever happens.
    std::string failure;
    try {
      runSave(*next);
      continue;
    } catch (const std::exception& exception) {
      failure = exception.what();
    } catch (...) {
      failure = "unknown error";
    }
    muxing.store(false);
    logFormat("save: FAILED request=%llu %s", static_cast<unsigned long long>(next->id), failure.c_str());
    events.emit("error", {{"code", "ENCODER_FAIL"}, {"request", next->id}, {"message", "Save failed: " + failure}});
  }
}

void ReplayRing::Impl::runSave(const SaveRequest& request)
{
  // An elevated core (Recording priority) writes only where the user's own
  // non-elevated account could, so the RPC-configurable folder cannot be used
  // to create files in protected locations.
  if (!interactiveUserCanWrite(request.dir.c_str())) {
    logFormat("save: REFUSED clips folder not writable by the interactive user: %s", request.dir.c_str());
    events.emit("error", {{"code", "STORAGE_DENIED"},
                          {"request", request.id},
                          {"message", "Your Windows account can't write to the clips folder: " + request.dir}});
    return;
  }
  const auto plan = waitAndPlan(request);
  if (!plan) {
    events.emit("error", {{"code", "ENCODER_FAIL"},
                          {"request", request.id},
                          {"message", "Replay ring save failed (ring empty?)"}});
    return;
  }

  muxing.store(true);
  std::string error;
  const std::string path = newCapturePath(request.dir, "clip", error);
  const size_t packets = plan->packets();
  bool success = false;
  if (!path.empty()) {
    logFormat("save: snapshot %zu packets -> %s", packets, path.c_str());
    success = writeClip(*plan, path, error);
    if (!success)
      removeFile(path); // an index-less MP4 cannot be opened by anything
  }
  muxing.store(false);
  logFormat("save: mux %s (success=%d err=%s)", path.c_str(), success ? 1 : 0, error.c_str());

  if (!success) {
    const std::string where = path.empty() ? std::string() : " (" + path + ")";
    events.emit("error", {{"code", "ENCODER_FAIL"},
                          {"request", request.id},
                          {"message", "Save failed: " + error + where}});
    return;
  }
  nlohmann::json saved = {{"request", request.id},
                          {"path", path},
                          {"requestedSec", request.durationSec},
                          {"actualSec", plan->seconds()}};
  // Where frames were lost inside this clip, as seconds from its first
  // presented frame.
  if (const LagSource* history = lag.load()) {
    nlohmann::json info = history->lagJson(plan->startUs, plan->endUs);
    if (!info.is_null()) {
      logFormat("save: lag %s frames=%u lagged=%u skipped=%u segments=%zu cause=%s", path.c_str(),
                info.value("frames", 0u), info.value("lagged", 0u), info.value("skipped", 0u),
                info.contains("segments") ? info["segments"].size() : size_t{0},
                info.value("cause", std::string("ok")).c_str());
      saved["lag"] = std::move(info);
    }
  }
  events.emit("clip.saved", saved);
}

std::optional<ClipPlan> ReplayRing::Impl::waitAndPlan(const SaveRequest& request)
{
  // Packets trail capture by the pipeline's delay: wait until the requested
  // moment was encoded instead of cutting at whatever had arrived when the key
  // was pressed. While a starved encoder works through its queue, keep waiting
  // as long as video still arrives, so the clip contains that moment.
  constexpr int kDeliveryWaitMs = 1500;
  constexpr auto kMaxEncoderCatchUp = seconds(30);
  constexpr auto kNoVideoProgress = seconds(2);
  // Audio normally leads video; when a device or the mixer is behind, the last
  // blocks follow within a few periods.
  constexpr auto kAudioTail = milliseconds(500);

  const auto waitStart = steady_clock::now();
  auto lastProgress = waitStart;
  std::unique_lock<std::mutex> lock(ringMutex);
  auto observed = store.latestVideoUs();
  lock.unlock();
  // The normal case: what was captured before the key press is still inside
  // the encoders and arrives within their latency (x264 holds over half a
  // second). The loop below deals with encoders that are further behind.
  source.waitDelivered(request.endUs, kDeliveryWaitMs);
  lock.lock();
  if (store.empty())
    return std::nullopt;
  std::optional<steady_clock::time_point> videoReady;
  ++waiters;
  while (collecting && !failed) {
    const auto now = steady_clock::now();
    const auto latest = store.latestVideoUs();
    if (latest != observed) {
      observed = latest;
      lastProgress = now;
    }
    if (latest && *latest >= request.endUs) {
      const auto audioEnd = store.audioEndUs();
      if (!audioEnd || *audioEnd >= request.endUs)
        break;
      if (!videoReady)
        videoReady = now;
      if (now - *videoReady >= kAudioTail)
        break;
    } else if (now - waitStart >= kMaxEncoderCatchUp || now - lastProgress >= kNoVideoProgress) {
      break;
    }
    packetCv.wait_for(lock, milliseconds(100));
  }
  --waiters;
  const auto latest = store.latestVideoUs();
  if (!latest)
    return std::nullopt;
  // Never end after the newest video: audio over a frozen or missing picture
  // is worse than a slightly shorter clip.
  const int64_t endUs = std::min(request.endUs, *latest);
  PacketStore::Snapshot snapshot = store.snapshot();
  lock.unlock();

  const int64_t waitedMs = duration_cast<milliseconds>(steady_clock::now() - waitStart).count();
  if (waitedMs >= 1000 || request.endUs - endUs >= 500000)
    logFormat("save: video encoder catch-up waited_ms=%lld clip_end_short_ms=%lld", static_cast<long long>(waitedMs),
              static_cast<long long>((request.endUs - endUs) / 1000));
  return planClip(std::move(snapshot), endUs, request.durationSec);
}

bool ReplayRing::Impl::writeClip(const ClipPlan& plan, const std::string& path, std::string& error)
{
  // Set before the worker started and cleared after it ended.
  const MediaFormat& media = *format;
  const auto writer = Mp4Writer::create();
  if (!writer->open(path, media, Mp4Writer::Mode::Clip, plan.startUs, error))
    return false;
  if (!plan.forEachPacket([&](const EncodedPacket& packet) { return writer->write(packet, error); }))
    return false;
  return writer->finish(error);
}

} // namespace shard
