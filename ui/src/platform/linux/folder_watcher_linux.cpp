#include "platform/folder_watcher.h"

#include "platform/threads.h"

#include <map>
#include <mutex>
#include <set>
#include <thread>

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>

namespace shard::ui::platform {

namespace {

class LinuxFolderWatcher final : public FolderWatcher {
public:
  explicit LinuxFolderWatcher(Changed changed)
      : changed_(std::move(changed)), inotify_(inotify_init1(IN_NONBLOCK | IN_CLOEXEC)),
        wake_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)), thread_([this] { run(); })
  {
  }

  ~LinuxFolderWatcher() override
  {
    {
      const std::lock_guard lock(mutex_);
      stopping_ = true;
    }
    wake();
    thread_.join();
    close(inotify_);
    close(wake_);
  }

  void watch(std::vector<std::string> folders) override
  {
    {
      const std::lock_guard lock(mutex_);
      wanted_ = std::set<std::string>(folders.begin(), folders.end());
    }
    wake();
  }

private:
  void wake()
  {
    const uint64_t one = 1;
    [[maybe_unused]] const ssize_t written = write(wake_, &one, sizeof(one));
  }

  void run()
  {
    setThreadName("folder watcher");
    for (;;) {
      pollfd fds[2] = {{inotify_, POLLIN, 0}, {wake_, POLLIN, 0}};
      if (poll(fds, 2, -1) < 0 && errno != EINTR)
        return;
      if (fds[1].revents) {
        uint64_t count = 0;
        [[maybe_unused]] const ssize_t got = read(wake_, &count, sizeof(count));
        if (!update())
          return;
      }
      if (fds[0].revents)
        readEvents();
    }
  }

  bool update()
  {
    std::set<std::string> wanted;
    {
      const std::lock_guard lock(mutex_);
      if (stopping_)
        return false;
      wanted = wanted_;
    }
    for (auto it = folders_.begin(); it != folders_.end();) {
      if (wanted.erase(it->second)) {
        ++it;
        continue;
      }
      inotify_rm_watch(inotify_, it->first);
      it = folders_.erase(it);
    }
    for (const auto& path : wanted) {
      const int id = inotify_add_watch(inotify_, path.c_str(),
                                       IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF |
                                           IN_MOVE_SELF | IN_ONLYDIR);
      if (id >= 0) {
        folders_[id] = path;
        changed_(path, {});
      }
    }
    return true;
  }

  void readEvents()
  {
    alignas(inotify_event) char buffer[16384];
    ssize_t length = 0;
    while ((length = read(inotify_, buffer, sizeof(buffer))) > 0) {
      for (ssize_t at = 0; at < length;) {
        const auto* event = reinterpret_cast<const inotify_event*>(buffer + at);
        at += static_cast<ssize_t>(sizeof(inotify_event) + event->len);
        if (event->mask & IN_Q_OVERFLOW) {
          for (const auto& [id, path] : folders_)
            changed_(path, {});
          continue;
        }
        const auto folder = folders_.find(event->wd);
        if (folder == folders_.end())
          continue;
        const std::string path = folder->second;
        if (event->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) {
          if (!(event->mask & IN_IGNORED))
            inotify_rm_watch(inotify_, event->wd);
          folders_.erase(folder);
          changed_(path, {});
        } else {
          changed_(path, event->len ? event->name : "");
        }
      }
    }
  }

  Changed changed_;
  int inotify_ = -1;
  int wake_ = -1;
  std::mutex mutex_;
  std::set<std::string> wanted_;
  bool stopping_ = false;
  std::map<int, std::string> folders_; // thread only
  std::thread thread_;
};

} // namespace

std::unique_ptr<FolderWatcher> FolderWatcher::create(Changed changed)
{
  return std::make_unique<LinuxFolderWatcher>(std::move(changed));
}

} // namespace shard::ui::platform
