#include "linux_logic_tests.h"
#include "test_util.h"

#include "capture/linux/vkcapture_protocol.h"

#include <cstring>

using namespace shard;
using namespace shard::capture::vkcapture;

namespace {

using Bytes = std::array<uint8_t, kMessageSize>;

template <class T>
void put(Bytes& bytes, size_t offset, T value)
{
  std::memcpy(bytes.data() + offset, &value, sizeof(value));
}

Bytes hello(const char* exe)
{
  Bytes bytes{};
  bytes[0] = 10;
  std::memcpy(bytes.data() + 1, exe, std::min<size_t>(std::strlen(exe), 48));
  return bytes;
}

Bytes texture(uint8_t planes = 1)
{
  Bytes bytes{};
  bytes[0] = 11;
  bytes[1] = planes;
  put<int32_t>(bytes, 2, 2560);
  put<int32_t>(bytes, 6, 1440);
  put<uint32_t>(bytes, 10, gpu::kDrmXbgr2101010);
  for (uint8_t i = 0; i < planes && i < 4; i++) {
    put<int32_t>(bytes, 14 + i * size_t{4}, 10240 + i);
    put<int32_t>(bytes, 30 + i * size_t{4}, 4096 * i);
  }
  put<uint64_t>(bytes, 46, 0x0200000000000a01);
  put<uint32_t>(bytes, 54, 99);
  bytes[58] = 1;
  put<uint32_t>(bytes, 59, 1000104008);
  return bytes;
}

void testMessages()
{
  auto message = parseMessage(hello("eldenring.exe"), 0);
  const auto* greeting = std::get_if<Hello>(&message);
  CHECK(greeting && greeting->exe == "eldenring.exe");
  CHECK(std::holds_alternative<std::monostate>(parseMessage(hello(""), 0)));
  CHECK(std::holds_alternative<std::monostate>(parseMessage(hello("x"), 1)));
  // A name that fills the field has no terminator.
  const std::string lengthy(60, 'a');
  message = parseMessage(hello(lengthy.c_str()), 0);
  CHECK(std::holds_alternative<Hello>(message) && std::get<Hello>(message).exe.size() == 48);

  message = parseMessage(texture(2), 2);
  const auto* picture = std::get_if<Texture>(&message);
  CHECK(picture != nullptr);
  if (picture) {
    CHECK_EQ(picture->image.width, 2560u);
    CHECK_EQ(picture->image.height, 1440u);
    CHECK_EQ(picture->image.format, gpu::kDrmXbgr2101010);
    CHECK_EQ(picture->image.modifier, uint64_t{0x0200000000000a01});
    CHECK_EQ(picture->image.planeCount, 2);
    CHECK_EQ(picture->image.planes[1].stride, 10241u);
    CHECK_EQ(picture->image.planes[1].offset, 4096u);
    CHECK_EQ(picture->image.planes[0].fd, -1);
    CHECK(picture->flipY);
    CHECK(picture->colorSpace == gpu::ColorSpace::Hdr10Pq);
  }

  const auto refused = [](const Bytes& bytes, size_t fds) {
    return std::holds_alternative<std::monostate>(parseMessage(bytes, fds));
  };
  CHECK(refused(texture(2), 1)); // a plane without memory
  CHECK(refused(texture(1), 0));
  CHECK(refused(texture(0), 0));
  CHECK(refused(texture(5), 5));
  Bytes bad = texture();
  put<int32_t>(bad, 2, -1);
  CHECK(refused(bad, 1));
  bad = texture();
  put<int32_t>(bad, 6, 1 << 20);
  CHECK(refused(bad, 1));
  bad = texture();
  put<int32_t>(bad, 14, -4);
  CHECK(refused(bad, 1));
  bad = texture();
  put<uint32_t>(bad, 10, gpu::fourcc('N', 'V', '1', '2'));
  CHECK(refused(bad, 1));
  CHECK(refused(Bytes{}, 0));

  Bytes scrgb = texture();
  put<uint32_t>(scrgb, 59, 1000104002);
  message = parseMessage(scrgb, 1);
  CHECK(std::holds_alternative<Texture>(message) &&
        std::get<Texture>(message).colorSpace == gpu::ColorSpace::Scrgb);
}

void testControl()
{
  DeviceUuid uuid;
  for (size_t i = 0; i < uuid.size(); i++)
    uuid[i] = static_cast<uint8_t>(i + 1);
  const auto bytes = encodeControl(true, Transfer::Modifiers, uuid);
  CHECK_EQ(bytes.size(), size_t{32});
  CHECK(bytes[0] == 1 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0);
  CHECK(bytes[4] == 1 && bytes[19] == 16 && bytes[20] == 0 && bytes[31] == 0);
  const auto flags = [&](bool capturing, Transfer transfer) {
    const auto b = encodeControl(capturing, transfer, uuid);
    return b[0] * 1000 + b[1] * 100 + b[2] * 10 + b[3];
  };
  CHECK_EQ(flags(true, Transfer::NoModifiers), 1100);
  CHECK_EQ(flags(true, Transfer::Linear), 1010);
  CHECK_EQ(flags(true, Transfer::SystemMemory), 1011);
  CHECK_EQ(flags(false, Transfer::SystemMemory), 0);
}

void testExchange()
{
  Exchange exchange;
  CHECK(!exchange.timedOut(1'000'000));
  exchange.start(0);
  CHECK(!exchange.timedOut(5000));
  CHECK(exchange.timedOut(5002));
  exchange.textureArrived();
  CHECK(!exchange.timedOut(1'000'000));
  CHECK(exchange.textureUnusable(10000));
  CHECK(exchange.transfer() == Transfer::NoModifiers);
  CHECK(exchange.timedOut(15001));
  CHECK(exchange.textureUnusable(10000));
  CHECK(exchange.transfer() == Transfer::Linear);
  CHECK(exchange.textureUnusable(10000));
  CHECK(exchange.transfer() == Transfer::SystemMemory);
  CHECK(!exchange.textureUnusable(10000));
  exchange.start(20000);
  CHECK(exchange.transfer() == Transfer::Modifiers);
}

void testClients()
{
  const std::vector<Client> clients{{1, 100, "Game.exe"}, {2, 200, "other"}, {3, 300, "game.exe"}, {4, 200, "other"}};
  const auto id = [&](uint32_t pid, const char* exe) {
    const Client* client = findClient(clients, pid, exe);
    return client ? client->id : 0;
  };
  CHECK_EQ(id(100, "game.exe"), uint64_t{1}); // the process itself before a newer namesake
  CHECK_EQ(id(999, "GAME.EXE"), uint64_t{3});
  CHECK_EQ(id(200, ""), uint64_t{4});
  CHECK_EQ(id(999, "none"), uint64_t{0});
  CHECK_EQ(id(0, ""), uint64_t{0});
  const std::string full(60, 'b');
  const std::vector<Client> cut{{1, 5, std::string(47, 'B')}};
  CHECK(findClient(cut, 6, full) == &cut[0]);
}

} // namespace

void testVkcaptureProtocol()
{
  testMessages();
  testControl();
  testExchange();
  testClients();
}
