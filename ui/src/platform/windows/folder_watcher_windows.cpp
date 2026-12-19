#include "platform/folder_watcher.h"

#include "platform/threads.h"
#include "platform/windows/win_util.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace shard::ui::platform {

namespace {

constexpr ULONG_PTR kFolderKey = 0;
constexpr ULONG_PTR kUpdateKey = 1;
constexpr ULONG_PTR kStopKey = 2;

struct Folder {
  OVERLAPPED overlapped{}; // first: completions are matched by its address
  std::string path;
  Handle handle;
  alignas(DWORD) BYTE buffer[16384];

  bool read()
  {
    overlapped = {};
    return ReadDirectoryChangesW(handle.get(), buffer, sizeof(buffer), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME, nullptr,
                                 &overlapped, nullptr) != FALSE;
  }
};

class WindowsFolderWatcher final : public FolderWatcher {
public:
  explicit WindowsFolderWatcher(Changed changed)
      : changed_(std::move(changed)), port_(CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1)),
        thread_([this] { run(); })
  {
  }

  ~WindowsFolderWatcher() override
  {
    PostQueuedCompletionStatus(port_.get(), 0, kStopKey, nullptr);
    thread_.join();
  }

  void watch(std::vector<std::string> folders) override
  {
    {
      const std::lock_guard lock(mutex_);
      wanted_ = std::set<std::string>(folders.begin(), folders.end());
    }
    PostQueuedCompletionStatus(port_.get(), 0, kUpdateKey, nullptr);
  }

private:
  void run()
  {
    setThreadName("folder watcher");
    bool stopping = false;
    while (!stopping || !folders_.empty()) {
      DWORD bytes = 0;
      ULONG_PTR key = 0;
      OVERLAPPED* overlapped = nullptr;
      const BOOL ok = GetQueuedCompletionStatus(port_.get(), &bytes, &key, &overlapped, INFINITE);
      if (overlapped) {
        onChange(reinterpret_cast<Folder*>(overlapped), ok && !stopping, bytes);
      } else if (key == kStopKey) {
        stopping = true;
        for (auto& [address, folder] : folders_)
          CancelIoEx(folder->handle.get(), &folder->overlapped);
      } else if (key == kUpdateKey && !stopping) {
        update();
      } else if (!ok) {
        return; // the port itself failed
      }
    }
  }

  void update()
  {
    std::set<std::string> wanted;
    {
      const std::lock_guard lock(mutex_);
      wanted = wanted_;
    }
    // Memory stays until the cancelled request reports back: the system still
    // writes into it.
    for (auto& [address, folder] : folders_)
      if (!wanted.erase(folder->path))
        CancelIoEx(folder->handle.get(), &folder->overlapped);
    for (const auto& path : wanted) {
      auto folder = std::make_unique<Folder>();
      folder->path = path;
      folder->handle = Handle(CreateFileW(widen(path).c_str(), FILE_LIST_DIRECTORY,
                                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                          FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr));
      if (!folder->handle || !CreateIoCompletionPort(folder->handle.get(), port_.get(), kFolderKey, 0) || !folder->read())
        continue;
      Folder* address = folder.get();
      folders_.emplace(address, std::move(folder));
      changed_(path, {});
    }
  }

  void onChange(Folder* folder, bool ok, DWORD bytes)
  {
    const auto it = folders_.find(folder);
    if (it == folders_.end())
      return;
    if (!ok) { // cancelled, or the folder is gone
      const std::string path = folder->path;
      folders_.erase(it);
      bool wanted = false;
      {
        const std::lock_guard lock(mutex_);
        wanted = wanted_.count(path) != 0;
      }
      if (wanted)
        changed_(path, {});
      return;
    }
    std::vector<std::string> names;
    if (bytes == 0)
      names.emplace_back(); // more happened than fits the buffer
    for (DWORD at = 0; at < bytes;) {
      const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(folder->buffer + at);
      names.push_back(narrow({info->FileName, info->FileNameLength / sizeof(wchar_t)}));
      if (!info->NextEntryOffset)
        break;
      at += info->NextEntryOffset;
    }
    const std::string path = folder->path;
    if (!folder->read()) {
      folders_.erase(it);
      names.emplace_back();
    }
    for (const auto& name : names)
      changed_(path, name);
  }

  Changed changed_;
  Handle port_;
  std::mutex mutex_;
  std::set<std::string> wanted_;
  std::map<Folder*, std::unique_ptr<Folder>> folders_; // thread only
  std::thread thread_;
};

} // namespace

std::unique_ptr<FolderWatcher> FolderWatcher::create(Changed changed)
{
  return std::make_unique<WindowsFolderWatcher>(std::move(changed));
}

} // namespace shard::ui::platform
