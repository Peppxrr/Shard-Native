#include "capture/linux/desktop_feed.h"

#include "capture/linux/screencast_portal.h"
#include "log.h"
#include "media/clock.h"
#include "platform/window_system.h"

#include <chrono>
#include <utility>

namespace shard::capture {

namespace {

int64_t nowMs() { return mediaNowUs() / 1000; }

bool wanted(const std::map<const void*, DesktopFeed::Demand>& demands)
{
  for (const auto& [source, demand] : demands) {
    platform::TopLevelWindow window;
    if (demand.shown || (demand.window && platform::queryWindow(demand.window, window)))
      return true;
  }
  return false;
}

} // namespace

DesktopFeed& DesktopFeed::instance()
{
  static DesktopFeed feed;
  return feed;
}

DesktopFeed::~DesktopFeed()
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable())
    thread_.join();
}

void DesktopFeed::setStateDirectory(const std::filesystem::path& directory)
{
  std::lock_guard<std::mutex> lock(mutex_);
  tokenFile_ = directory / "linux-capture.json";
}

void DesktopFeed::setImportFormats(std::vector<StreamFormat> formats)
{
  std::lock_guard<std::mutex> lock(mutex_);
  formats_ = std::move(formats);
}

void DesktopFeed::want(const void* source, const Demand& demand)
{
  std::lock_guard<std::mutex> lock(mutex_);
  demands_[source] = demand;
  if (!thread_.joinable() && !stopping_)
    thread_ = std::thread([this] { run(); });
  wake_.notify_all();
}

void DesktopFeed::forget(const void* source)
{
  std::lock_guard<std::mutex> lock(mutex_);
  demands_.erase(source);
}

void DesktopFeed::setMonitor(int index)
{
  std::lock_guard<std::mutex> lock(mutex_);
  monitor_ = index;
}

int DesktopFeed::monitor() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return session_.monitor();
}

void DesktopFeed::restart()
{
  std::lock_guard<std::mutex> lock(mutex_);
  session_.requestRestart();
  wake_.notify_all();
}

std::string DesktopFeed::reason() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return session_.reason();
}

// Portal calls block, and the user may take minutes to answer the dialog, so
// this thread does nothing else.
void DesktopFeed::run()
{
  ScreencastPortal portal;
  const auto fail = [&](const char* reason) {
    stream_.stop();
    portal.close();
    std::lock_guard<std::mutex> lock(mutex_);
    session_.failed(reason, nowMs());
  };
  std::unique_lock<std::mutex> lock(mutex_);
  while (!stopping_) {
    const auto demands = demands_;
    const int monitor = monitor_;
    lock.unlock();
    const bool needed = wanted(demands); // asks the window system
    if (stream_.session() && portal.closedByDesktop()) {
      logLine("[capture] the desktop ended the screen sharing");
      stream_.stop();
      portal.close();
      lock.lock();
      session_.stopped();
      lock.unlock();
    } else if (stream_.failed()) {
      fail("pipewire_failed");
    }
    lock.lock();
    session_.want(needed, monitor, nowMs());
    const auto action = session_.next(nowMs());
    if (action == DesktopSession::Action::None) {
      wake_.wait_for(lock, std::chrono::milliseconds(200));
      continue;
    }
    const auto tokenFile = tokenFile_;
    const auto formats = formats_;
    lock.unlock();

    stream_.stop();
    portal.close();
    if (action == DesktopSession::Action::Close) {
      logLine("[capture] desktop capture is not needed any more");
      lock.lock();
      continue;
    }
    ScreencastPortal::Cast cast;
    std::string reason;
    const auto outcome = portal.open(
        loadRestoreToken(tokenFile, monitor),
        [this] {
          std::lock_guard<std::mutex> guard(mutex_);
          return stopping_;
        },
        cast, reason);
    if (outcome == ScreencastPortal::Outcome::Granted) {
      // The old token is used up, so an empty one has to be stored as well.
      if (!tokenFile.empty() && !saveRestoreToken(tokenFile, monitor, cast.stream.restoreToken))
        logFormat("[capture][warn] %s cannot be written; the desktop will ask again next time", tokenFile.c_str());
      if (cast.stream.restoreToken.empty())
        logLine("[capture] the desktop did not remember the permission and will ask again next time");
      if (!stream_.start(cast.fd, cast.stream, formats))
        fail("pipewire_unavailable");
    }
    lock.lock();
    switch (outcome) {
    case ScreencastPortal::Outcome::Granted:
      if (stream_.session())
        session_.opened(nowMs());
      break;
    case ScreencastPortal::Outcome::Denied:
      logLine("[capture] the screen sharing dialog was closed without a choice");
      session_.denied();
      break;
    case ScreencastPortal::Outcome::Failed:
      session_.failed(reason, nowMs());
      break;
    case ScreencastPortal::Outcome::Cancelled:
      break;
    }
  }
  lock.unlock();
  stream_.stop();
  portal.close();
}

} // namespace shard::capture
