#include "capture/linux/vkcapture_server.h"

#include "capture/linux/vulkan_layer.h"
#include "log.h"
#include "media/clock.h"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <span>
#include <utility>

namespace shard::capture::vkcapture {

namespace {

constexpr int64_t kListenRetryMs = 10000;
// A game has one or two; more is somebody playing with the socket.
constexpr size_t kMaxConnections = 64;

int64_t nowMs() { return mediaNowUs() / 1000; }

void closeAll(std::vector<int>& descriptors)
{
  for (const int fd : descriptors)
    ::close(fd);
  descriptors.clear();
}

} // namespace

SharedPicture::~SharedPicture()
{
  for (int i = 0; i < texture.image.planeCount; i++)
    if (texture.image.planes[i].fd >= 0)
      ::close(texture.image.planes[i].fd);
}

const char* loadedApi(uint32_t pid)
{
  std::ifstream maps("/proc/" + std::to_string(pid) + "/maps");
  if (!maps)
    return nullptr;
  const char* api = "";
  bool any = false;
  for (std::string line; std::getline(maps, line);) {
    any = true;
    if (line.find(kLayerLibrary) != std::string::npos)
      return "vulkan";
    if (line.find(kGlLibrary) != std::string::npos)
      api = "opengl";
  }
  return any ? api : nullptr;
}

Server& Server::instance()
{
  static Server server;
  return server;
}

Server::~Server()
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  wake();
  if (thread_.joinable())
    thread_.join();
  if (wakeFd_ >= 0)
    ::close(wakeFd_);
}

void Server::wake()
{
  const uint64_t one = 1;
  if (wakeFd_ >= 0 && ::write(wakeFd_, &one, sizeof(one)) < 0) {
    // Full means it is awake already.
  }
}

void Server::setTarget(uint32_t pid, const std::string& exe, const DeviceUuid& device)
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    target_ = {pid, exe, device};
    if (!thread_.joinable()) {
      wakeFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
      if (wakeFd_ < 0) {
        logFormat("[capture][warn] vkcapture: no eventfd (errno %d)", errno);
        return;
      }
      thread_ = std::thread([this] { run(); });
    }
  }
  wake();
}

void Server::retry()
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    retry_ = true;
  }
  wake();
}

std::string Server::problem() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return problem_;
}

std::string Server::api() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return picture_ ? api_ : std::string();
}

void Server::current(std::shared_ptr<const SharedPicture>& out) const
{
  std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
  if (lock)
    out = picture_;
}

void Server::unusable(uint64_t number)
{
  unusable_.store(number);
  wake();
}

void Server::publish(std::shared_ptr<const SharedPicture> picture)
{
  std::lock_guard<std::mutex> lock(mutex_);
  picture_.swap(picture);
}

bool Server::listen()
{
  listener_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (listener_ < 0)
    return false;
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  constexpr size_t kLength = sizeof(kSocketName) - 1;
  static_assert(kLength + 1 <= sizeof(address.sun_path));
  std::memcpy(address.sun_path + 1, kSocketName, kLength);
  const auto size = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + kLength);
  if (::bind(listener_, reinterpret_cast<const sockaddr*>(&address), size) == 0 && ::listen(listener_, 8) == 0)
    return true;
  const int error = errno;
  ::close(listener_);
  listener_ = -1;
  errno = error;
  return false;
}

void Server::accept()
{
  const int socket = ::accept4(listener_, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
  if (socket < 0)
    return;
  ucred peer{};
  socklen_t size = sizeof(peer);
  // Abstract sockets have no file permissions; other users stay out.
  if (getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || peer.uid != geteuid() ||
      connections_.size() >= kMaxConnections) {
    ::close(socket);
    return;
  }
  Connection connection;
  connection.client.id = ++clients_;
  connection.client.pid = static_cast<uint32_t>(peer.pid);
  connection.socket = socket;
  connections_.push_back(std::move(connection));
}

bool Server::receive(Connection& connection)
{
  for (;;) {
    uint8_t bytes[kMessageSize];
    // Never more than what is missing of one message, so that the descriptors
    // always belong to it.
    iovec part{bytes, kMessageSize - connection.received.size()};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * gpu::kMaxDmaBufPlanes)];
    msghdr message{};
    message.msg_iov = &part;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    const ssize_t count = ::recvmsg(connection.socket, &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (count < 0)
      return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    for (cmsghdr* c = CMSG_FIRSTHDR(&message); c; c = CMSG_NXTHDR(&message, c)) {
      if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
        continue;
      const size_t n = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
      const size_t before = connection.descriptors.size();
      connection.descriptors.resize(before + n);
      std::memcpy(connection.descriptors.data() + before, CMSG_DATA(c), n * sizeof(int));
    }
    if (count == 0 || (message.msg_flags & MSG_CTRUNC))
      return false;
    connection.received.insert(connection.received.end(), bytes, bytes + count);
    if (connection.received.size() == kMessageSize && !handle(connection))
      return false;
  }
}

bool Server::handle(Connection& connection)
{
  const Message message = parseMessage(std::span<const uint8_t, kMessageSize>(connection.received.data(), kMessageSize),
                                       connection.descriptors.size());
  connection.received.clear();
  if (const auto* hello = std::get_if<Hello>(&message)) {
    connection.client.exe = hello->exe;
    const char* api = loadedApi(connection.client.pid);
    connection.api = api ? api : "";
    logFormat("[capture] vkcapture: %s (pid %u) can be captured", hello->exe.c_str(), connection.client.pid);
    return true;
  }
  const auto* texture = std::get_if<Texture>(&message);
  if (!texture) {
    logFormat("[capture][warn] vkcapture: pid %u sent something that is not understood", connection.client.pid);
    return false;
  }
  if (connection.client.id != active_) {
    closeAll(connection.descriptors); // a game that was just let go
    return true;
  }
  auto picture = std::make_shared<SharedPicture>();
  picture->number = ++pictures_;
  picture->texture = *texture;
  for (size_t i = 0; i < connection.descriptors.size(); i++)
    picture->texture.image.planes[i].fd = connection.descriptors[i];
  connection.descriptors.clear();
  picture->systemMemory = exchange_.transfer() == Transfer::SystemMemory;
  exchange_.textureArrived();
  const auto& image = texture->image;
  logFormat("[capture] vkcapture: picture %ux%u %s, layout 0x%llx%s", image.width, image.height,
            gpu::fourccName(image.format).c_str(), static_cast<unsigned long long>(image.modifier),
            picture->systemMemory ? ", through system memory" : "");
  publish(std::move(picture));
  return true;
}

bool Server::sendControl(const Connection& connection, bool capturing)
{
  DeviceUuid device;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    device = target_.device;
  }
  const auto bytes = encodeControl(capturing, exchange_.transfer(), device);
  return ::send(connection.socket, bytes.data(), bytes.size(), MSG_DONTWAIT | MSG_NOSIGNAL) ==
         static_cast<ssize_t>(bytes.size());
}

Server::Connection* Server::find(uint64_t id)
{
  const auto it = std::find_if(connections_.begin(), connections_.end(),
                               [&](const Connection& connection) { return connection.client.id == id; });
  return it == connections_.end() ? nullptr : &*it;
}

void Server::hangUp(uint64_t id)
{
  Connection* connection = find(id);
  if (!connection)
    return;
  ::close(connection->socket);
  closeAll(connection->descriptors);
  if (id == active_) {
    active_ = 0;
    publish(nullptr);
  }
  connections_.erase(connections_.begin() + (connection - connections_.data()));
}

void Server::converse(int64_t now)
{
  uint32_t pid = 0;
  std::string exe;
  bool retry = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pid = target_.pid;
    exe = target_.exe;
    retry = std::exchange(retry_, false);
  }
  std::vector<Client> clients;
  for (const auto& connection : connections_)
    clients.push_back(connection.client);
  const Client* wanted = pid || !exe.empty() ? findClient(clients, pid, exe) : nullptr;
  const uint64_t wantedId = wanted ? wanted->id : 0;
  const bool ask = wantedId && (wantedId != active_ || (retry && gaveUp_));
  if (wantedId != active_) {
    if (const Connection* old = find(active_))
      sendControl(*old, false);
    active_ = 0;
    publish(nullptr);
  }
  if (ask) {
    active_ = wantedId;
    gaveUp_ = false;
    exchange_.start(now);
    const Connection& connection = *find(active_);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      api_ = connection.api;
    }
    if (!sendControl(connection, true))
      hangUp(active_);
  }

  const uint64_t unusable = unusable_.exchange(0);
  if (active_ && unusable && unusable == pictures_ && !gaveUp_) {
    publish(nullptr);
    if (exchange_.textureUnusable(now)) {
      logLine("[capture] vkcapture: the GPU cannot read the game's picture, asking for a simpler one");
      if (!sendControl(*find(active_), true))
        hangUp(active_);
    } else {
      gaveUp_ = true;
      logLine("[capture][warn] vkcapture: none of the game's pictures can be read");
    }
  }
  if (active_ && !gaveUp_ && exchange_.timedOut(now)) {
    logLine("[capture][warn] vkcapture: the game does not answer");
    hangUp(active_); // its library connects again
  }
  std::lock_guard<std::mutex> lock(mutex_);
  problem_ = listener_ < 0 ? "vkcapture_socket_busy" : active_ && gaveUp_ ? "vkcapture_picture_unusable" : "";
}

void Server::run()
{
  for (;;) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stopping_)
        break;
    }
    const int64_t now = nowMs();
    if (listener_ < 0 && now >= listenAgainMs_) {
      const bool first = listenAgainMs_ == 0;
      listenAgainMs_ = now + kListenRetryMs;
      if (listen())
        logLine("[capture] vkcapture: waiting for games started with OBS_VKCAPTURE=1");
      else if (first)
        logFormat("[capture][warn] vkcapture: the socket belongs to another program, probably OBS (errno %d)", errno);
    }
    converse(now);

    std::vector<pollfd> polled{{wakeFd_, POLLIN, 0}, {listener_, POLLIN, 0}}; // poll() skips a listener of -1
    std::vector<uint64_t> ids;
    for (const auto& connection : connections_) {
      polled.push_back({connection.socket, POLLIN, 0});
      ids.push_back(connection.client.id);
    }
    if (::poll(polled.data(), polled.size(), 250) <= 0)
      continue;
    if (polled[0].revents) {
      uint64_t count = 0;
      while (::read(wakeFd_, &count, sizeof(count)) > 0) {
      }
    }
    for (size_t i = 0; i < ids.size(); i++)
      if (polled[i + 2].revents)
        if (Connection* connection = find(ids[i]); connection && !receive(*connection))
          hangUp(ids[i]);
    if (polled[1].revents)
      accept();
  }
  if (const Connection* connection = find(active_))
    sendControl(*connection, false);
  while (!connections_.empty())
    hangUp(connections_.back().client.id);
  if (listener_ >= 0)
    ::close(listener_);
}

} // namespace shard::capture::vkcapture
