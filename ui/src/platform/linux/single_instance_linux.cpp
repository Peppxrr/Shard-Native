#include "platform/single_instance.h"

#include "platform/threads.h"

#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <thread>

namespace shard::ui::platform {

namespace {

namespace fs = std::filesystem;

// Abstract socket names live as long as the socket and need no file. Keyed by
// user and folder, since the namespace is shared by everyone on the machine.
sockaddr_un addressFor(const std::string& folder, socklen_t& length)
{
  std::error_code ec;
  std::string path = fs::weakly_canonical(fs::u8path(folder), ec).string();
  if (ec)
    path = folder;
  while (path.size() > 1 && path.back() == '/')
    path.pop_back();
  uint64_t hash = 14695981039346656037ull; // FNV-1a
  for (const char c : path)
    hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
  char name[64];
  std::snprintf(name, sizeof(name), "shard-%u-%016llx", static_cast<unsigned>(getuid()),
                static_cast<unsigned long long>(hash));
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path + 1, name, std::strlen(name)); // leading NUL: abstract
  length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + std::strlen(name));
  return address;
}

class LinuxInstance final : public SingleInstance {
public:
  LinuxInstance(int server, Handler handler) : server_(server), handler_(std::move(handler))
  {
    if (pipe(stop_) == 0)
      thread_ = std::thread([this] { listen(); });
  }
  ~LinuxInstance() override
  {
    if (thread_.joinable()) {
      [[maybe_unused]] const auto written = write(stop_[1], "x", 1);
      thread_.join();
    }
    close(stop_[0]);
    close(stop_[1]);
    close(server_);
  }

private:
  void listen()
  {
    setThreadName("single instance");
    for (;;) {
      pollfd waiting[2] = {{server_, POLLIN, 0}, {stop_[0], POLLIN, 0}};
      if (poll(waiting, 2, -1) < 0 || waiting[1].revents)
        return;
      const int client = accept(server_, nullptr, nullptr);
      if (client < 0)
        continue;
      std::string message;
      char buffer[4096];
      // A second start writes everything at once and closes; a stuck one is
      // given up on after a second.
      for (pollfd one{client, POLLIN, 0}; message.size() < 32768 && poll(&one, 1, 1000) > 0;) {
        const ssize_t got = read(client, buffer, sizeof(buffer));
        if (got <= 0)
          break;
        message.append(buffer, static_cast<size_t>(got));
      }
      close(client);
      std::vector<std::string> args;
      for (size_t start = 0; start < message.size();) {
        const size_t end = std::min(message.find('\0', start), message.size());
        args.push_back(message.substr(start, end - start));
        start = end + 1;
      }
      handler_(std::move(args));
    }
  }

  int server_;
  Handler handler_;
  int stop_[2] = {-1, -1};
  std::thread thread_;
};

// The system would not tell; the app runs anyway.
class Unchecked final : public SingleInstance {};

} // namespace

std::unique_ptr<SingleInstance> SingleInstance::claim(const std::string& userDataDir, const std::vector<std::string>& args,
                                                      Handler handler)
{
  socklen_t length = 0;
  const sockaddr_un address = addressFor(userDataDir, length);
  const int server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (server < 0)
    return std::make_unique<Unchecked>();
  if (bind(server, reinterpret_cast<const sockaddr*>(&address), length) == 0 && ::listen(server, 4) == 0)
    return std::make_unique<LinuxInstance>(server, std::move(handler));
  const int reason = errno;
  close(server);
  if (reason != EADDRINUSE)
    return std::make_unique<Unchecked>();
  // Taken: hand the arguments over. The first instance may still be starting.
  for (int attempt = 0; attempt < 30; ++attempt) {
    const int client = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (client >= 0 && connect(client, reinterpret_cast<const sockaddr*>(&address), length) == 0) {
      std::string message;
      for (const auto& arg : args.empty() ? std::vector<std::string>{""} : args)
        message += arg + '\0';
      [[maybe_unused]] const auto written = write(client, message.data(), message.size());
      close(client);
      return nullptr;
    }
    if (client >= 0)
      close(client);
    usleep(100 * 1000);
  }
  return nullptr;
}

} // namespace shard::ui::platform
