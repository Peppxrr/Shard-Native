#include "themes/tree_watcher.h"

#include "platform/threads.h"

#include <cerrno>
#include <cstdint>
#include <map>
#include <thread>

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>

namespace shard::ui::themes {

namespace fs = std::filesystem;

namespace {

class LinuxTreeWatcher final : public TreeWatcher {
public:
  LinuxTreeWatcher(int inotify, int stop, fs::path folder, std::function<void()> changed)
      : inotify_(inotify), stop_(stop), changed_(std::move(changed)), thread_([this, folder = std::move(folder)] { run(folder); })
  {
  }

  ~LinuxTreeWatcher() override
  {
    const uint64_t one = 1;
    [[maybe_unused]] const ssize_t written = write(stop_, &one, sizeof(one));
    thread_.join();
    close(inotify_);
    close(stop_);
  }

private:
  // inotify watches single folders, so every folder gets its own watch.
  void add(const fs::path& folder)
  {
    const int id = inotify_add_watch(inotify_, folder.c_str(),
                                     IN_CLOSE_WRITE | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_ONLYDIR | IN_DONT_FOLLOW);
    if (id < 0)
      return;
    folders_[id] = folder;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
      if (it->symlink_status(ec).type() == fs::file_type::directory)
        add(it->path());
  }

  void readEvents()
  {
    alignas(inotify_event) char buffer[16384];
    for (ssize_t size; (size = read(inotify_, buffer, sizeof(buffer))) > 0;) {
      for (ssize_t at = 0; at < size;) {
        const auto* event = reinterpret_cast<const inotify_event*>(buffer + at);
        at += static_cast<ssize_t>(sizeof(inotify_event) + event->len);
        const auto parent = folders_.find(event->wd);
        if (parent == folders_.end())
          continue;
        if (event->mask & IN_IGNORED)
          folders_.erase(parent);
        else if ((event->mask & IN_ISDIR) && (event->mask & (IN_CREATE | IN_MOVED_TO)))
          add(parent->second / event->name);
      }
    }
  }

  void run(const fs::path& folder)
  {
    platform::setThreadName("theme watcher");
    add(folder);
    bool pending = false;
    for (;;) {
      pollfd fds[2] = {{inotify_, POLLIN, 0}, {stop_, POLLIN, 0}};
      const int ready = poll(fds, 2, pending ? kThemeReloadDelayMs : -1);
      if (ready < 0 && errno != EINTR)
        return;
      if (fds[1].revents)
        return;
      if (ready == 0) {
        pending = false;
        changed_();
      } else if (ready > 0) {
        readEvents();
        pending = true;
      }
    }
  }

  int inotify_, stop_;
  std::function<void()> changed_;
  std::map<int, fs::path> folders_;
  std::thread thread_; // last: it uses everything above
};

} // namespace

std::unique_ptr<TreeWatcher> TreeWatcher::watch(const fs::path& folder, std::function<void()> changed)
{
  std::error_code ec;
  if (!fs::is_directory(folder, ec))
    return nullptr;
  const int inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  const int stop = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (inotify < 0 || stop < 0) {
    if (inotify >= 0)
      close(inotify);
    if (stop >= 0)
      close(stop);
    return nullptr;
  }
  return std::make_unique<LinuxTreeWatcher>(inotify, stop, folder, std::move(changed));
}

} // namespace shard::ui::themes
