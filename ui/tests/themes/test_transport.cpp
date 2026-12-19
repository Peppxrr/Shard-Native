// The real transport against a server inside of this test: what it sends, and
// that no server can make it wait, take too much or lead it into the local
// network. Nothing leaves this PC.
#include "loopback_server.h"
#include "theme_tests.h"

#include "themes/remote/https_transport.h"
#include "themes/remote/public_address.h"
#include "themes/remote/remote_files.h"

#include <chrono>

using namespace shard::ui::themes;
using themetest::LoopbackServer;
using Client = LoopbackServer::Client;
using std::chrono::milliseconds;
using std::chrono::steady_clock;

namespace {

struct Answer {
  HttpsResponse response;
  std::string error;
  size_t received = 0;
  double seconds = 0;
};

Answer get(HttpsTransport& transport, const HttpsUrl& url, HttpsLimits limits, const std::atomic<bool>& cancelled)
{
  Answer out;
  const auto start = steady_clock::now();
  try {
    out.response = transport.get(url, limits, cancelled, out.received);
  } catch (const std::runtime_error& error) {
    out.error = error.what();
  }
  out.seconds = std::chrono::duration<double>(steady_clock::now() - start).count();
  return out;
}

using Addresses = std::vector<std::string>;

std::unique_ptr<HttpsTransport> transportTo(const LoopbackServer& server, Addresses addresses = {"127.0.0.1"})
{
  return createLoopbackTransport({.port = server.port(), .allowLocal = true, .proxy = "", .addresses = std::move(addresses)});
}

// No system knows this name, so an answer also shows that the transport connects
// to the address it was given instead of looking again.
Answer get(const LoopbackServer& server, HttpsLimits limits = {1 << 20, milliseconds(5000)})
{
  const std::atomic<bool> cancelled{false};
  return get(*transportTo(server), {"shard-test.invalid", "/a%20b.css?v=1"}, limits, cancelled);
}

void testAnswers()
{
  const LoopbackServer plain([](Client& client) { client.send("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nSet-Cookie: a=b\r\n\r\nhello"); });
  for (int i = 0; i < 2; ++i) {
    const Answer answer = get(plain);
    CHECK_EQ(answer.error, "");
    CHECK_EQ(answer.response.status, 200);
    CHECK_EQ(answer.response.body, "hello");
    CHECK_EQ(answer.received, size_t{5});
  }
  const auto requests = const_cast<LoopbackServer&>(plain).requests();
  CHECK_EQ(requests.size(), size_t{2});
  for (const std::string& request : requests) {
    CHECK(request.starts_with("GET /a%20b.css?v=1 HTTP/1.1\r\n"));
    CHECK(request.find("Host: shard-test.invalid:") != std::string::npos);
    for (const char* header : {"Cookie", "Referer", "Authorization"})
      CHECK(request.find(header) == std::string::npos);
  }

  // A redirect is only reported.
  LoopbackServer redirect([](Client& client) { client.send("HTTP/1.1 302 Found\r\nLocation: https://example.com/b\r\nContent-Length: 0\r\n\r\n"); });
  const Answer moved = get(redirect);
  CHECK_EQ(moved.response.status, 302);
  CHECK_EQ(moved.response.location, "https://example.com/b");
  CHECK_EQ(redirect.requests().size(), size_t{1});

  // Where only one of its two addresses works, as in a network without IPv6.
  const std::atomic<bool> cancelled{false};
  CHECK_EQ(get(*transportTo(plain, {"::1", "127.0.0.1"}), {"shard-test.invalid", "/"}, {1 << 20, milliseconds(8000)}, cancelled).response.body, "hello");
  CHECK(get(*transportTo(plain, {}), {"shard-test.invalid", "/"}, {1 << 20, milliseconds(5000)}, cancelled).error.starts_with("The server cannot be reached"));

  const LoopbackServer closing([](Client&) {});
  CHECK(get(closing).error.starts_with("The server cannot be reached"));
}

void testLimits()
{
  // Says nothing about its size and never ends.
  const LoopbackServer endless([](Client& client) {
    client.send("HTTP/1.1 200 OK\r\n\r\n");
    while (client.send(std::string(64 * 1024, 'x'))) {
    }
  });
  const Answer large = get(endless, {100'000, milliseconds(5000)});
  CHECK_EQ(large.error, "The file is too large.");
  CHECK(large.received > 100'000 && large.received < 200'000);

  // A byte now and then keeps every single wait short. The whole still ends.
  const LoopbackServer body([](Client& client) {
    client.send("HTTP/1.1 200 OK\r\nContent-Length: 1000000\r\n\r\n");
    client.drip("x");
  });
  const LoopbackServer headers([](Client& client) {
    client.send("HTTP/1.1 200 OK\r\n");
    client.drip("X-Header: 1\r\n");
  });
  const LoopbackServer silent([](Client& client) { client.hold(); });
  for (const LoopbackServer* server : {&body, &headers, &silent}) {
    const Answer late = get(*server, {1 << 20, milliseconds(500)});
    CHECK_EQ(late.error, "The server did not answer in time.");
    CHECK(late.seconds > 0.4 && late.seconds < 5);

    // When the app closes or another theme is chosen.
    std::atomic<bool> cancelled{false};
    std::thread user([&] {
      std::this_thread::sleep_for(milliseconds(200));
      cancelled = true;
    });
    const Answer stopped = get(*transportTo(*server), {"shard-test.invalid", "/"}, {1 << 20, milliseconds(20'000)}, cancelled);
    user.join();
    CHECK_EQ(stopped.error, "Cancelled.");
    CHECK(stopped.seconds < 5); // curl looks once a second
  }

  // All files of a theme together.
  const shardtest::TempDir temp;
  RemoteFiles files(temp.path / "web", transportTo(body), [] { return int64_t{1}; });
  RemoteBudget budget{1 << 20, milliseconds(400)};
  const std::atomic<bool> cancelled{false};
  const auto start = steady_clock::now();
  for (const char* url : {"https://a.example.com/a.png", "https://a.example.com/b.png", "https://a.example.com/c.png"})
    CHECK_THROWS(files.fetch(url, RemoteKind::Asset, budget, cancelled));
  CHECK(steady_clock::now() - start < milliseconds(5000));
}

void testLocalNetwork()
{
  LoopbackServer server([](Client& client) { client.send("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello"); });
  const std::atomic<bool> cancelled{false};
  const HttpsLimits limits{1 << 20, milliseconds(5000)};
  std::vector<std::optional<Addresses>> cases = {std::nullopt, Addresses{"127.0.0.1"}, Addresses{"::1"}, Addresses{"::ffff:127.0.0.1"}};
  for (const auto& addresses : cases) {
    const auto transport = createLoopbackTransport({.port = server.port(), .allowLocal = false, .proxy = "", .addresses = addresses});
    for (int i = 0; i < 25; ++i)
      CHECK_EQ(get(*transport, {"localhost", "/"}, limits, cancelled).error, "The address leads into the local network.");
  }
  std::this_thread::sleep_for(milliseconds(100));
  CHECK_EQ(server.requests().size(), size_t{0}); // not even connected
  // The one for themes, which checks before it connects to port 443.
  CHECK_EQ(get(*createHttpsTransport(), {"localhost", "/"}, limits, cancelled).error, "The address leads into the local network.");

  // A proxy may be in there, and looks for the server itself.
  const std::string proxy = "127.0.0.1:" + std::to_string(server.port());
  const Answer through = get(*createLoopbackTransport({.port = 80, .allowLocal = false, .proxy = proxy, .addresses = Addresses{}}), {"shard-test.invalid", "/a"}, limits, cancelled);
  CHECK_EQ(through.response.body, "hello");
  CHECK_EQ(server.requests().size(), size_t{1});
  CHECK(server.requests()[0].starts_with("GET http://shard-test.invalid/a HTTP/1.1\r\n"));

  for (const char* text : {"1.1.1.1", "8.8.8.8", "100.63.255.255", "100.128.0.1", "172.15.0.1", "172.32.0.1", "192.167.1.1", "198.20.0.1", "223.255.255.255", "2606:4700::1111", "2a00:1450:4001::200e",
                           "::ffff:8.8.8.8", "64:ff9b::808:808"})
    CHECK(isPublicAddress(themetest::addressBytes(text)));
  for (const char* text : {"0.0.0.0", "10.1.2.3", "100.64.0.1", "127.0.0.1", "127.255.0.9", "169.254.169.254", "172.16.0.1", "172.31.255.255", "192.168.0.1", "192.0.2.1", "198.18.0.1", "224.0.0.251",
                           "239.1.1.1", "255.255.255.255", "::", "::1", "fe80::1", "fc00::1", "fd12:3456::1", "ff02::1", "2001:db8::1", "2001::1", "2002:a00:1::1", "::ffff:127.0.0.1", "::ffff:192.168.1.1",
                           "64:ff9b::a00:1", "::10.0.0.1", "3fff::1"})
    CHECK(!isPublicAddress(themetest::addressBytes(text)));
  CHECK(!isPublicAddress({}));
}

} // namespace

void themetest::testTransport()
{
  testAnswers();
  testLimits();
  testLocalNetwork();
}
