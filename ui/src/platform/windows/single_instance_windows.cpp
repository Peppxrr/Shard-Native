#include "platform/single_instance.h"

#include "platform/threads.h"
#include "platform/windows/win_util.h"

#include <cstdio>
#include <thread>

namespace shard::ui::platform {

namespace {

constexpr DWORD kMessageBytes = 32 * 1024;

// The same folder always gives the same name. Kernel objects cannot have a
// backslash in their names, so the path itself will not do.
std::wstring nameFor(const std::string& folder)
{
  std::wstring path = widen(folder);
  wchar_t full[32768];
  if (const DWORD length = GetFullPathNameW(path.c_str(), 32768, full, nullptr); length && length < 32768)
    path.assign(full, length);
  while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/'))
    path.pop_back();
  CharLowerBuffW(path.data(), static_cast<DWORD>(path.size()));
  uint64_t hash = 14695981039346656037ull; // FNV-1a
  for (const wchar_t c : path)
    hash = (hash ^ c) * 1099511628211ull;
  wchar_t name[32];
  swprintf_s(name, L"Shard-%016llx", hash);
  return name;
}

std::string pack(const std::vector<std::string>& args)
{
  std::string out;
  for (const auto& arg : args)
    out += arg + '\0';
  return out;
}

class WindowsInstance final : public SingleInstance {
public:
  WindowsInstance(Handle mutex, std::wstring pipe, Handler handler)
      : mutex_(std::move(mutex)), pipe_(std::move(pipe)), handler_(std::move(handler)),
        stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), thread_([this] { listen(); })
  {
  }

  ~WindowsInstance() override
  {
    SetEvent(stop_.get());
    thread_.join();
  }

private:
  // False when asked to stop.
  bool finish(HANDLE pipe, OVERLAPPED& io, DWORD& bytes)
  {
    const HANDLE either[] = {stop_.get(), io.hEvent};
    if (WaitForMultipleObjects(2, either, FALSE, INFINITE) == WAIT_OBJECT_0) {
      CancelIo(pipe);
      GetOverlappedResult(pipe, &io, &bytes, TRUE);
      return false;
    }
    return true;
  }

  void listen()
  {
    setThreadName("single instance");
    const Handle pipe(CreateNamedPipeW(pipe_.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
                                       PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, 0,
                                       kMessageBytes, 0, nullptr));
    const Handle signal(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::string buffer(kMessageBytes, '\0');
    while (pipe) {
      OVERLAPPED io{};
      io.hEvent = signal.get();
      DWORD bytes = 0;
      bool connected = ConnectNamedPipe(pipe.get(), &io) != FALSE;
      if (const DWORD error = GetLastError(); !connected && error == ERROR_IO_PENDING) {
        if (!finish(pipe.get(), io, bytes))
          return;
        connected = GetOverlappedResult(pipe.get(), &io, &bytes, FALSE) != FALSE;
      } else if (!connected) {
        connected = error == ERROR_PIPE_CONNECTED;
      }
      if (connected) {
        bool read = ReadFile(pipe.get(), buffer.data(), kMessageBytes, &bytes, &io) != FALSE;
        if (!read && GetLastError() == ERROR_IO_PENDING) {
          if (!finish(pipe.get(), io, bytes))
            return;
          read = GetOverlappedResult(pipe.get(), &io, &bytes, FALSE) != FALSE;
        } else if (read) {
          GetOverlappedResult(pipe.get(), &io, &bytes, FALSE);
        }
        if (read) {
          std::vector<std::string> args;
          for (size_t start = 0; start < bytes;) {
            const size_t end = std::min<size_t>(buffer.find('\0', start), bytes);
            args.push_back(buffer.substr(start, end - start));
            start = end + 1;
          }
          handler_(std::move(args));
        }
      }
      DisconnectNamedPipe(pipe.get());
      ResetEvent(signal.get());
    }
    WaitForSingleObject(stop_.get(), INFINITE);
  }

  Handle mutex_;
  std::wstring pipe_;
  Handler handler_;
  Handle stop_;
  std::thread thread_;
};

// Only a running app can let another one come to the front, and only while it
// was started by the user itself, which a second start has just been.
void handOver(const std::wstring& pipeName, const std::vector<std::string>& args)
{
  // The first instance may still be starting, or ending.
  for (int attempt = 0; attempt < 30; ++attempt) {
    const Handle pipe(CreateFileW(pipeName.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    if (pipe) {
      ULONG server = 0;
      if (GetNamedPipeServerProcessId(pipe.get(), &server))
        AllowSetForegroundWindow(server);
      const std::string message = pack(args.empty() ? std::vector<std::string>{""} : args);
      DWORD written = 0;
      if (WriteFile(pipe.get(), message.data(), static_cast<DWORD>(std::min<size_t>(message.size(), kMessageBytes)), &written,
                    nullptr))
        return;
    }
    Sleep(100);
  }
}

} // namespace

std::unique_ptr<SingleInstance> SingleInstance::claim(const std::string& userDataDir, const std::vector<std::string>& args,
                                                      Handler handler)
{
  const std::wstring name = nameFor(userDataDir);
  const std::wstring pipe = L"\\\\.\\pipe\\" + name;
  Handle mutex(CreateMutexW(nullptr, FALSE, (L"Local\\" + name).c_str()));
  if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    mutex.reset();
    handOver(pipe, args);
    return nullptr;
  }
  return std::make_unique<WindowsInstance>(std::move(mutex), pipe, std::move(handler));
}

} // namespace shard::ui::platform
