#include "linux_logic_tests.h"
#include "test_util.h"

#include "capture/linux/desktop_stream.h"
#include "capture/linux/portal_protocol.h"
#include "platform/linux/render_nodes.h"
#include "platform/linux/text_file.h"

#include <array>

using namespace shard;
using namespace shard::capture;
using Action = DesktopSession::Action;
using State = DesktopSession::State;

namespace {

void testOffers()
{
  constexpr uint64_t kTiled = 0x0200000000000001, kLinear = gpu::kModifierLinear;
  FormatOffers offers({{gpu::kDrmXrgb8888, {kTiled, kLinear}}, {gpu::kDrmAbgr8888, {kTiled}}, {gpu::kDrmR8, {kLinear}}});
  auto list = offers.list();
  // GPU memory first, then all four formats in shared memory; R8 is no picture.
  CHECK_EQ(list.size(), size_t{6});
  CHECK((list[0] == StreamFormat{gpu::kDrmXrgb8888, {kTiled, kLinear}}));
  CHECK((list[1] == StreamFormat{gpu::kDrmAbgr8888, {kTiled}}));
  for (size_t i = 2; i < list.size(); i++)
    CHECK(list[i].modifiers.empty());

  CHECK(offers.reject(gpu::kDrmXrgb8888, kTiled));
  CHECK(!offers.reject(gpu::kDrmXrgb8888, kTiled));
  CHECK((offers.list()[0] == StreamFormat{gpu::kDrmXrgb8888, {kLinear}}));
  CHECK(offers.reject(gpu::kDrmXrgb8888, kLinear));
  CHECK(!offers.sharedMemoryOnly());
  CHECK(offers.reject(gpu::kDrmAbgr8888, kTiled));
  CHECK(offers.sharedMemoryOnly());
  CHECK_EQ(offers.list().size(), size_t{4});
  CHECK(FormatOffers().sharedMemoryOnly());
}

// A 3x2 picture with one letter per pixel, stored the way `transform` stores it,
// must come back as it was.
void testTransforms()
{
  const std::string upright = "abc"
                              "def";
  struct Case {
    StreamTransform transform;
    uint32_t width, height;
    const char* stored;
  };
  // Counter-clockwise turns, then mirrored left to right first.
  const Case cases[] = {
      {StreamTransform::None, 3, 2, "abcdef"},      {StreamTransform::Rotated90, 2, 3, "cfbead"},
      {StreamTransform::Rotated180, 3, 2, "fedcba"}, {StreamTransform::Rotated270, 2, 3, "daebfc"},
      {StreamTransform::Flipped, 3, 2, "cbafed"},    {StreamTransform::Flipped90, 2, 3, "adbecf"},
      {StreamTransform::Flipped180, 3, 2, "defabc"}, {StreamTransform::Flipped270, 2, 3, "fcebda"},
  };
  for (const auto& c : cases) {
    const FrameCopy copy = planFrameCopy(c.width, c.height, std::nullopt, c.transform);
    CHECK_EQ(copy.width, 3u);
    CHECK_EQ(copy.height, 2u);
    std::string out;
    for (int y = 0; y < static_cast<int>(copy.height); y++)
      for (int x = 0; x < static_cast<int>(copy.width); x++) {
        const int sx = copy.originX + x * copy.stepX[0] + y * copy.stepY[0];
        const int sy = copy.originY + x * copy.stepX[1] + y * copy.stepY[1];
        const bool inside = sx >= 0 && sy >= 0 && sx < static_cast<int>(c.width) && sy < static_cast<int>(c.height);
        CHECK(inside);
        out += inside ? c.stored[static_cast<uint32_t>(sy) * c.width + static_cast<uint32_t>(sx)] : '?';
      }
    CHECK_EQ(out, upright);
  }
}

void testCrop()
{
  auto copy = planFrameCopy(1920, 1088, StreamCrop{0, 0, 1920, 1080}, StreamTransform::None);
  CHECK_EQ(copy.width, 1920u);
  CHECK_EQ(copy.height, 1080u);
  copy = planFrameCopy(100, 50, StreamCrop{10, 5, 20, 8}, StreamTransform::Rotated180);
  CHECK_EQ(copy.width, 20u);
  CHECK_EQ(copy.originX, 29);
  CHECK_EQ(copy.originY, 12);
  // Nonsense is ignored, an overhang is cut.
  copy = planFrameCopy(100, 50, StreamCrop{-1, 0, 20, 8}, StreamTransform::None);
  CHECK_EQ(copy.width, 100u);
  copy = planFrameCopy(100, 50, StreamCrop{0, 0, 0, 0}, StreamTransform::None);
  CHECK_EQ(copy.height, 50u);
  copy = planFrameCopy(100, 50, StreamCrop{90, 40, 4000, 4000000000u}, StreamTransform::None);
  CHECK_EQ(copy.width, 10u);
  CHECK_EQ(copy.height, 10u);
}

void testFrameTime()
{
  constexpr int64_t now = 50'000'000;
  CHECK_EQ(frameTimeUs(49'990'000'000, 0, now), int64_t{49'990'000});
  CHECK_EQ(frameTimeUs(0, 49'980'000'000u, now), int64_t{49'980'000});
  CHECK_EQ(frameTimeUs(0, 0, now), now);
  // Stream time from zero, another clock, a future frame.
  CHECK_EQ(frameTimeUs(1'000, 49'980'000'000u, now), int64_t{49'980'000});
  CHECK_EQ(frameTimeUs(1'700'000'000'000'000'000, 0, now), now);
  CHECK_EQ(frameTimeUs(50'050'000'000, 0, now), now);
  CHECK_EQ(frameTimeUs(-5, UINT64_MAX, now), now);
}

void testSession()
{
  DesktopSession s;
  CHECK(s.next(0) == Action::None);
  s.want(true, 0, 0);
  CHECK(s.next(0) == Action::Open);
  CHECK(s.next(1) == Action::None);
  CHECK_EQ(s.reason(), std::string("portal_waiting"));
  // The watchdog asks every three seconds while the dialog is open.
  for (int64_t t = 3000; t < 30000; t += 3000) {
    s.requestRestart();
    CHECK(s.next(t) == Action::None);
  }
  s.opened(30000);
  CHECK_EQ(s.reason(), std::string());
  s.requestRestart();
  CHECK(s.next(31000) == Action::None);
  s.requestRestart();
  CHECK(s.next(41000) == Action::Reopen);
  s.opened(41100);

  // A rebuild of the sources keeps the session; a real end closes it.
  s.want(false, 0, 50000);
  CHECK(s.next(50100) == Action::None);
  s.want(true, 0, 51000);
  CHECK(s.next(51000) == Action::None);
  s.want(false, 0, 60000);
  CHECK(s.next(66000) == Action::Close);
  CHECK(s.state() == State::Idle);

  // Another monitor needs another session.
  s.want(true, 0, 70000);
  CHECK(s.next(70000) == Action::Open);
  s.opened(70001);
  s.want(true, 1, 70002);
  CHECK(s.next(70003) == Action::Reopen);
  CHECK_EQ(s.monitor(), 1);

  // "No" stays "no" until something changes.
  s.denied();
  CHECK_EQ(s.reason(), std::string("portal_denied"));
  for (int64_t t = 71000; t < 1000000; t += 3000) {
    s.requestRestart();
    CHECK(s.next(t) == Action::None);
  }
  s.want(false, 1, 1000000);
  s.want(true, 1, 1100000);
  CHECK(s.next(1100000) == Action::None);
  s.want(true, 0, 1100001);
  CHECK(s.next(1100001) == Action::Open);
  s.opened(1100002);

  // Ended from the desktop's own indicator: not again for this game.
  s.stopped();
  CHECK_EQ(s.reason(), std::string("portal_stopped"));
  s.want(false, 0, 1200000);
  s.want(true, 0, 1201000);
  CHECK(s.next(1201000) == Action::None);
  s.want(false, 0, 1300000);
  s.want(true, 0, 1400000);
  CHECK(s.next(1400000) == Action::Open);

  // Errors are tried again, less and less often.
  s.failed("portal_unavailable", 1400000);
  CHECK_EQ(s.reason(), std::string("portal_unavailable"));
  CHECK(s.next(1402000) == Action::None);
  CHECK(s.next(1403000) == Action::Open);
  s.failed("portal_unavailable", 1403000);
  CHECK(s.next(1408000) == Action::None);
  CHECK(s.next(1409000) == Action::Open);
  for (int i = 0; i < 10; i++)
    s.failed("portal_unavailable", 1409000);
  CHECK(s.next(1468000) == Action::None);
  CHECK(s.next(1469000) == Action::Open);
}

void testPortal()
{
  CHECK_EQ(portalRequestPath(":1.234", "shard_7"), std::string("/org/freedesktop/portal/desktop/request/1_234/shard_7"));
  CHECK(portalAnswer(0) == PortalAnswer::Granted);
  CHECK(portalAnswer(1) == PortalAnswer::Cancelled);
  CHECK(portalAnswer(2) == PortalAnswer::Failed);
  CHECK_EQ(portalCursorMode(1, 7), 0u);
  CHECK_EQ(portalCursorMode(4, 7), 2u);
  CHECK_EQ(portalCursorMode(5, 5), 1u);
  CHECK_EQ(portalCursorMode(5, 4), 0u);

  using nlohmann::json;
  CHECK_EQ(portalSessionHandle(json{{"session_handle", "/org/x"}}).value_or(""), std::string("/org/x"));
  CHECK(!portalSessionHandle(json{{"session_handle", 3}}));
  CHECK(!portalSessionHandle(json{{"session_handle", "x"}}));
  CHECK(!portalSessionHandle(json::object()));
  CHECK(!portalSessionHandle(json()));

  // streams a(ua{sv}) as the D-Bus side hands it over.
  auto stream = portalStream(json::parse(
      R"({"streams":[[87,{"id":"0","position":[0,0],"size":[2560,1440],"source_type":1,"pipewire-serial":4711}]],
          "restore_token":"4f1e"})"));
  CHECK(stream.has_value());
  if (stream) {
    CHECK_EQ(stream->nodeId, 87u);
    CHECK_EQ(stream->serial.value_or(0), uint64_t{4711});
    CHECK_EQ(stream->restoreToken, std::string("4f1e"));
  }
  stream = portalStream(json::parse(R"({"streams":[[87,{}]]})"));
  CHECK(stream && !stream->serial && stream->restoreToken.empty());
  for (const char* bad : {"{}", "[]", R"({"streams":[]})", R"({"streams":[7]})", R"({"streams":[["x",{}]]})"})
    CHECK(!portalStream(json::parse(bad)));
}

void testRestoreToken()
{
  const shardtest::TempDir dir;
  const auto file = dir.path / "config" / "linux-capture.json";
  CHECK_EQ(loadRestoreToken(file, 0), std::string());
  CHECK(saveRestoreToken(file, 1, "abc"));
  CHECK_EQ(loadRestoreToken(file, 1), std::string("abc"));
  CHECK_EQ(loadRestoreToken(file, 0), std::string()); // another monitor: ask
  CHECK(!std::filesystem::exists(dir.path / "config" / "linux-capture.json.tmp"));
  // What the Electron version wrote.
  shardtest::writeFile(file, "{\n  \"monitor\": 0,\n  \"restoreToken\": \"old\"\n}\n");
  CHECK_EQ(loadRestoreToken(file, 0), std::string("old"));
  shardtest::writeFile(file, "{\"monitor\":");
  CHECK_EQ(loadRestoreToken(file, 0), std::string());

  const auto text = dir.path / "a.json";
  CHECK(platform::writeFileIfChanged(text, "one"));
  const auto written = std::filesystem::last_write_time(text);
  CHECK(platform::writeFileIfChanged(text, "one"));
  CHECK(std::filesystem::last_write_time(text) == written);
  CHECK(platform::writeFileIfChanged(text, "two"));
  CHECK_EQ(shardtest::readFile(text), std::string("two"));
}

void testRenderNodes()
{
  const shardtest::TempDir dir;
  const auto drm = dir.path / "drm";
  const auto node = [&](const char* name, const char* vendor, const char* device, const char* boot, const char* slot) {
    shardtest::writeFile(drm / name / "device" / "vendor", vendor);
    shardtest::writeFile(drm / name / "device" / "device", device);
    if (*boot)
      shardtest::writeFile(drm / name / "device" / "boot_vga", boot);
    shardtest::writeFile(drm / name / "device" / "uevent", std::string("DRIVER=x\nPCI_SLOT_NAME=") + slot + "\n");
  };
  CHECK(platform::renderNodes(drm).empty());
  CHECK(!platform::preferredRenderNode({}));
  node("renderD129", "0x10de\n", "0x2684\n", "0\n", "0000:01:00.0");
  node("renderD128", "0x8086\n", "0xa7a0\n", "1\n", "0000:00:02.0");
  node("card0", "0x8086\n", "0xa7a0\n", "1\n", "0000:00:02.0");
  const auto nodes = platform::renderNodes(drm);
  CHECK_EQ(nodes.size(), size_t{2});
  if (nodes.size() == 2) {
    CHECK_EQ(nodes[0].minor, 128u);
    CHECK_EQ(nodes[1].vendorId, 0x10deu);
    CHECK_EQ(nodes[1].pciSlot, std::string("0000:01:00.0"));
    CHECK(platform::preferredRenderNode(nodes) == &nodes[0]);
  }
  // No boot GPU (some ARM boards and virtual machines): the first one.
  auto other = nodes;
  for (auto& entry : other)
    entry.bootVga = false;
  CHECK(platform::preferredRenderNode(other) == &other[0]);

  const auto ids = dir.path / "pci.ids";
  shardtest::writeFile(ids, "# list\n1002  AMD/ATI\n\t744c  Navi 31 [Radeon RX 7900 XTX]\n\t\t1002 0e3b  Board\n8086  Intel\n\ta7a0  Iris Xe\n");
  CHECK_EQ(platform::pciDeviceName(ids, 0x1002, 0x744c), std::string("AMD/ATI Navi 31 [Radeon RX 7900 XTX]"));
  CHECK_EQ(platform::pciDeviceName(ids, 0x8086, 0xa7a0), std::string("Intel Iris Xe"));
  CHECK_EQ(platform::pciDeviceName(ids, 0x1002, 0xa7a0), std::string("AMD/ATI"));
  CHECK_EQ(platform::pciDeviceName(dir.path / "none", 0x1002, 1), std::string());
  CHECK_EQ(gpu::fourccName(gpu::kDrmXrgb8888), std::string("XR24"));
}

} // namespace

void testDesktopStream()
{
  testOffers();
  testTransforms();
  testCrop();
  testFrameTime();
  testSession();
  testPortal();
  testRestoreToken();
  testRenderNodes();
}
