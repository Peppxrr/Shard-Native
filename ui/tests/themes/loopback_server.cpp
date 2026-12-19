#include "loopback_server.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <stdexcept>

namespace themetest {

namespace {

#ifdef _WIN32
using Socket = SOCKET;
void startSockets()
{
  static const int started = [] {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data);
  }();
  (void)started;
}
void closeSocket(Socket s) { ::closesocket(s); }
int waitFor(pollfd* set, int milliseconds) { return WSAPoll(set, 1, milliseconds); }
constexpr int kSendFlags = 0;
#else
using Socket = int;
void startSockets() {}
void closeSocket(Socket s) { ::close(s); }
int waitFor(pollfd* set, int milliseconds) { return ::poll(set, 1, milliseconds); }
constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

bool readable(uintptr_t socket, int milliseconds)
{
  pollfd set{};
  set.fd = static_cast<Socket>(socket);
  set.events = POLLIN;
  return waitFor(&set, milliseconds) > 0;
}

} // namespace

LoopbackServer::LoopbackServer(std::function<void(Client&)> answer) : answer_(std::move(answer))
{
  startSockets();
  const Socket socket = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t size = sizeof(address);
  if (::bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(socket, 8) != 0 ||
      ::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size) != 0)
    throw std::runtime_error("no server for the test");
  port_ = ntohs(address.sin_port);
  socket_ = static_cast<uintptr_t>(socket);
  thread_ = std::thread([this] { accept(); });
}

LoopbackServer::~LoopbackServer()
{
  stop_ = true;
  thread_.join();
  closeSocket(static_cast<Socket>(socket_));
  for (std::thread& client : clients_)
    client.join();
}

std::vector<std::string> LoopbackServer::requests()
{
  const std::lock_guard lock(mutex_);
  return requests_;
}

void LoopbackServer::accept()
{
  while (!stop_) {
    if (!readable(socket_, 20))
      continue;
    const Socket socket = ::accept(static_cast<Socket>(socket_), nullptr, nullptr);
    if (socket == static_cast<Socket>(-1))
      continue;
    size_t index = 0;
    {
      const std::lock_guard lock(mutex_);
      index = requests_.size();
      requests_.emplace_back();
    }
    clients_.emplace_back([this, socket, index] {
      Client client(*this, static_cast<uintptr_t>(socket));
      std::string request;
      char buffer[2048];
      while (!stop_ && request.find("\r\n\r\n") == std::string::npos) {
        if (!readable(client.socket_, 20))
          continue;
        const auto count = ::recv(socket, buffer, sizeof(buffer), 0);
        if (count <= 0)
          break;
        request.append(buffer, static_cast<size_t>(count));
      }
      {
        const std::lock_guard lock(mutex_);
        requests_[index] = request;
      }
      if (!request.empty())
        answer_(client);
      closeSocket(socket);
    });
  }
}

bool LoopbackServer::Client::gone(int milliseconds)
{
  char byte = 0;
  return server_.stop_ || (readable(socket_, milliseconds) && ::recv(static_cast<Socket>(socket_), &byte, 1, 0) <= 0);
}

bool LoopbackServer::Client::send(std::string_view text)
{
  while (!text.empty()) {
    const auto count = ::send(static_cast<Socket>(socket_), text.data(), static_cast<int>(std::min<size_t>(text.size(), 64 * 1024)), kSendFlags);
    if (count <= 0 || server_.stop_)
      return false;
    text.remove_prefix(static_cast<size_t>(count));
  }
  return true;
}

void LoopbackServer::Client::drip(std::string_view text)
{
  for (size_t i = 0; !gone(20) && send(text.substr(i, 1)); i = (i + 1) % text.size()) {
  }
}

void LoopbackServer::Client::hold()
{
  while (!gone(20)) {
  }
}

std::vector<uint8_t> addressBytes(const char* text)
{
  startSockets();
  std::vector<uint8_t> bytes(16);
  if (::inet_pton(AF_INET6, text, bytes.data()) == 1)
    return bytes;
  bytes.resize(4);
  if (::inet_pton(AF_INET, text, bytes.data()) == 1)
    return bytes;
  return {};
}

} // namespace themetest
