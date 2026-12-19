#include "themes/tree_watcher.h"

#include "platform/threads.h"
#include "platform/windows/win_util.h"

#include <thread>

namespace shard::ui::themes {

namespace {

using platform::Handle;

class WindowsTreeWatcher final : public TreeWatcher {
public:
  WindowsTreeWatcher(Handle folder, std::function<void()> changed)
      : folder_(std::move(folder)), event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
        changed_(std::move(changed)), thread_([this] { run(); })
  {
  }

  ~WindowsTreeWatcher() override
  {
    SetEvent(stop_.get());
    thread_.join();
  }

private:
  bool request()
  {
    overlapped_ = {};
    overlapped_.hEvent = event_.get();
    return ReadDirectoryChangesW(folder_.get(), buffer_, sizeof(buffer_), TRUE,
                                 FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE,
                                 nullptr, &overlapped_, nullptr) != FALSE;
  }

  void run()
  {
    platform::setThreadName("theme watcher");
    if (!request())
      return;
    const HANDLE events[] = {stop_.get(), event_.get()};
    bool pending = false;
    for (;;) {
      const DWORD result = WaitForMultipleObjects(2, events, FALSE, pending ? kThemeReloadDelayMs : INFINITE);
      if (result == WAIT_TIMEOUT) {
        pending = false;
        changed_();
        continue;
      }
      DWORD bytes = 0;
      if (result != WAIT_OBJECT_0 + 1) {
        // The system writes into the buffer until the request is really gone.
        CancelIoEx(folder_.get(), &overlapped_);
        GetOverlappedResult(folder_.get(), &overlapped_, &bytes, TRUE);
        return;
      }
      // What changed does not matter, nor whether the list was complete.
      if (!GetOverlappedResult(folder_.get(), &overlapped_, &bytes, FALSE) || !request())
        return;
      pending = true;
    }
  }

  Handle folder_, event_, stop_;
  std::function<void()> changed_;
  OVERLAPPED overlapped_ = {};
  alignas(DWORD) BYTE buffer_[16384];
  std::thread thread_; // last: it uses everything above
};

} // namespace

std::unique_ptr<TreeWatcher> TreeWatcher::watch(const std::filesystem::path& folder, std::function<void()> changed)
{
  Handle handle(CreateFileW(folder.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr));
  return handle ? std::make_unique<WindowsTreeWatcher>(std::move(handle), std::move(changed)) : nullptr;
}

} // namespace shard::ui::themes
