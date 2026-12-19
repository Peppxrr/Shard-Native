// Hotkeys: matching, the rules of the keyboard hook, choosing a new one, and
// who listens: the app or an elevated core.
#include "tests.h"

#include "platform/key_filter.h"
#include "services/hotkey_service.h"

#include <set>

using namespace shard::ui::services;
using namespace shard::ui::platform;
using nlohmann::json;
using Kind = HotkeyCapture::Kind;

namespace {

KeyLayout testLayout()
{
  return {[](char32_t c) -> uint32_t { return c == U'+' ? 0xbb : c == U'#' ? 0xbf : 0; },
          [](uint32_t vk) { return std::string(vk == 0xbb ? "+" : vk == 0xbf ? "#" : ""); }};
}

shard::contract::HotkeyEntry hotkey(const std::string& id, const std::string& accelerator)
{
  shard::contract::HotkeyEntry entry;
  entry.id = id;
  entry.accelerator = accelerator;
  entry.action = "save_clip";
  return entry;
}

void testMatcher()
{
  HotkeyMatcher matcher;
  const auto statuses = matcher.set({hotkey("a", "F8"), hotkey("b", "Ctrl+Shift+F8"), hotkey("c", ""), hotkey("d", "Nope"),
                                     hotkey("e", "Alt+#"), hotkey("f", "Ctrl+Plus")},
                                    testLayout());
  CHECK(statuses.size() == 6 && statuses[2].ok && !statuses[3].ok && !statuses[3].error.empty() && statuses[4].ok);
  CHECK_EQ(matcher.keys().size(), size_t{4});
  KeyPress press{0x77};
  CHECK_EQ(matcher.match(press), std::string("a"));
  press.ctrl = press.shift = true;
  CHECK_EQ(matcher.match(press), std::string("b"));
  press.alt = true;
  CHECK(matcher.match(press).empty()); // more modifiers than the hotkey has
  KeyPress held{0x77};
  held.repeat = true;
  CHECK(matcher.match(held).empty());
  KeyPress released{0x77};
  released.down = false;
  CHECK(matcher.match(released).empty());
  KeyPress layoutKey{0xbf};
  layoutKey.alt = true;
  CHECK_EQ(matcher.match(layoutKey), std::string("e"));
}

void testFilter()
{
  KeyFilter filter;
  std::set<uint32_t> system; // keys the system knows to be down
  bool ours = false;
  // One event through the hook; a swallowed one does not reach the system.
  const auto send = [&](uint32_t vk, bool down) {
    const auto verdict = filter.handle(vk, down, [&](uint32_t key) { return system.contains(key); }, [&] { return ours; });
    if (!verdict.swallow) {
      if (down)
        system.insert(vk);
      else
        system.erase(vk);
    }
    return verdict;
  };
  filter.watch({0x77});
  CHECK(!send('A', true).report && !send('A', false).report); // nobody's business
  CHECK(!send(0xa2, true).report);
  auto verdict = send(0x77, true);
  CHECK(verdict.report && !verdict.swallow && verdict.press.ctrl && !verdict.press.repeat);
  CHECK(send(0x77, true).press.repeat);
  send(0x77, false);

  // Capturing: only while our window has the focus. Ctrl was pressed before,
  // so its release must get through.
  filter.setExclusive(true);
  CHECK(!send('B', true).swallow && !send('B', false).swallow);
  ours = true;
  verdict = send(0xa0, true);
  CHECK(verdict.report && verdict.swallow);
  verdict = send('B', true);
  CHECK(verdict.report && verdict.swallow && verdict.press.ctrl && verdict.press.shift);
  CHECK(!send(0xa2, false).swallow && !system.contains(0xa2));
  // The end of a capture does not leak the rest of the keys it took.
  filter.setExclusive(false);
  CHECK(send('B', true).swallow && send('B', false).swallow && send(0xa0, false).swallow);
  CHECK(!send('B', true).swallow && system.contains('B'));
  CHECK(!send(0, true).report && !send(300, true).swallow);
}

void testCaptureRules()
{
  const auto layout = testLayout();
  const auto press = [&](KeyPress key) { return captureKey(key, layout, false); };
  KeyPress key{0xa2};
  CHECK(press(key)->kind == Kind::Pressing && press(key)->accelerator == "Ctrl+");
  key = {0xa0, true};
  CHECK_EQ(press(key)->accelerator, std::string("Ctrl+Shift+"));
  key.down = false;
  CHECK_EQ(press(key)->accelerator, std::string("Ctrl+"));
  key = {0x77, true, true, true};
  CHECK(press(key)->kind == Kind::Captured && press(key)->accelerator == "Ctrl+Alt+Shift+F8");
  key = {0xbb, true};
  CHECK_EQ(press(key)->accelerator, std::string("Ctrl+Plus"));
  key = {0x1b};
  CHECK(press(key)->kind == Kind::Cancelled);
  key = {0x77};
  key.meta = true;
  CHECK(press(key)->kind == Kind::Rejected && press(key)->error.find("Windows") != std::string::npos);
  CHECK(captureKey(key, layout, true)->error.find("Super") != std::string::npos);
  key = {0xe5}; // an IME key
  CHECK(!press(key));
  key = {0x77};
  key.repeat = true;
  CHECK(!press(key));
}

class FakeHook final : public KeyboardHook {
public:
  explicit FakeHook(Handler handler) : send(std::move(handler)) {}
  void watch(const std::vector<uint32_t>& keys) override { watched = keys; }
  void setExclusive(bool on) override { exclusive = on; }
  void reinstall() override { ++reinstalls; }
  bool installed() const override { return true; }
  Handler send;
  std::vector<uint32_t> watched;
  bool exclusive = false;
  int reinstalls = 0;
};

void testService()
{
  servicestest::TestLoop loop;
  FakeHook* hook = nullptr;
  std::vector<std::string> triggered;
  std::vector<json> bound;
  Callback<json> reply;
  bool covered = false;
  HotkeyOptions options;
  options.executor = loop.executor();
  options.layout = testLayout();
  options.bind = [&](json params, Callback<json> done) {
    bound.push_back(params["bindings"]);
    reply = std::move(done);
  };
  options.trigger = [&](const auto& entry) { triggered.push_back(entry.id); };
  options.coverageChanged = [&](bool value) { covered = value; };
  options.createHook = [&](KeyboardHook::Handler handler) {
    auto made = std::make_unique<FakeHook>(std::move(handler));
    hook = made.get();
    return made;
  };
  HotkeyManager hotkeys(std::move(options));
  hotkeys.apply({hotkey("a", "F8"), hotkey("b", "Nope")});
  CHECK(hotkeys.status().size() == 2 && !hotkeys.status()[1].ok && hook->watched.size() == 1);
  hook->send({0x77});
  loop.drain();
  CHECK_EQ(triggered.size(), size_t{1});

  // An ordinary core cannot help.
  hotkeys.coreReady();
  CHECK(bound.size() == 1 && bound[0].size() == 2);
  reply(Result<json>::success({{"supported", false}}));
  loop.drain();
  CHECK(!covered && hotkeys.backend() == "keyboard hook");
  // An elevated one takes over.
  hotkeys.coreReady();
  reply(Result<json>::success({{"supported", true},
                               {"results", {{{"id", "a"}, {"ok", true}}, {{"id", "b"}, {"ok", false}, {"error", "No"}}}}}));
  loop.drain();
  CHECK(covered && hotkeys.status()[0].ok && hotkeys.status()[1].error == "No");
  hook->send({0x77}); // not twice
  hotkeys.corePressed("a");
  loop.drain();
  CHECK_EQ(triggered.size(), size_t{2});
  hotkeys.coreGone();
  hook->send({0x77});
  loop.drain();
  CHECK(!covered && triggered.size() == 3);

  hotkeys.suspend();
  hook->send({0x77});
  loop.drain();
  hotkeys.resume();
  CHECK_EQ(triggered.size(), size_t{3});

  // Choosing a new one.
  std::vector<HotkeyCapture> seen;
  const auto note = [&](const HotkeyCapture& capture) { seen.push_back(capture); };
  hotkeys.beginCapture(note);
  CHECK(hook->exclusive);
  hook->send({0xa2});
  hook->send({0x77, true});
  loop.drain();
  CHECK(seen.size() == 2 && seen[1].kind == Kind::Captured && seen[1].accelerator == "Ctrl+F8" && !hook->exclusive);
  CHECK_EQ(triggered.size(), size_t{3});
  hotkeys.beginCapture(note);
  hotkeys.cancelCapture();
  hotkeys.cancelCapture();
  CHECK(seen.size() == 3 && seen[2].kind == Kind::Cancelled);
  hotkeys.systemResumed();
  CHECK_EQ(hook->reinstalls, 1);
  hotkeys.stop();
  hotkeys.beginCapture(note);
  loop.drain();
  CHECK(seen.size() == 4 && !seen[3].error.empty());
}

class FakePortal final : public ShortcutPortal {
public:
  void bind(std::vector<Shortcut> shortcuts, std::function<void(std::vector<ShortcutResult>)> done) override
  {
    last = shortcuts;
    std::vector<ShortcutResult> results;
    for (const auto& shortcut : shortcuts)
      results.push_back({shortcut.id, shortcut.id == "b" ? "Refused" : ""});
    done(std::move(results));
  }
  std::vector<Shortcut> last;
};

void testLinux()
{
  servicestest::TestLoop loop;
  std::vector<std::string> triggered;
  std::vector<json> bound;
  Callback<json> reply;
  FakePortal* portal = nullptr;
  std::function<void(const std::string&)> press;
  HotkeyOptions options;
  options.executor = loop.executor();
  options.linux = true;
  options.layout = testLayout();
  options.bind = [&](json params, Callback<json> done) {
    bound.push_back(params["bindings"]);
    reply = std::move(done);
  };
  options.trigger = [&](const auto& entry) { triggered.push_back(entry.id); };
  options.createHook = [](auto) -> std::unique_ptr<KeyboardHook> { throw std::runtime_error("no hook on Linux"); };
  options.createPortal = [&](std::function<void(const std::string&)> pressed) {
    press = std::move(pressed);
    auto made = std::make_unique<FakePortal>();
    portal = made.get();
    return made;
  };
  HotkeyManager hotkeys(std::move(options));
  hotkeys.apply({hotkey("a", "F8"), hotkey("b", "F9")});
  hotkeys.coreReady();
  reply(Result<json>::success({{"supported", true}, {"results", {{{"id", "a"}, {"ok", true}}, {{"id", "b"}, {"ok", true}}}}}));
  loop.drain();
  CHECK(hotkeys.status().size() == 2 && hotkeys.status()[1].ok);
  // The desktop lets go of the keys while a new one is chosen.
  std::vector<HotkeyCapture> seen;
  hotkeys.beginCapture([&](const HotkeyCapture& capture) { seen.push_back(capture); });
  CHECK(bound.back().empty());
  reply(Result<json>::success({{"supported", true}, {"results", json::array()}}));
  loop.drain();
  CHECK(hotkeys.status()[0].ok);
  hotkeys.windowKey({0x78});
  CHECK(seen.size() == 1 && seen[0].accelerator == "F9" && bound.back().size() == 2);

  // No KDE: the portal.
  hotkeys.coreReady();
  reply(Result<json>::failure("Method not found: hotkeys.bind"));
  loop.drain();
  CHECK(portal && portal->last.size() == 2 && portal->last[0].description == "Save clip");
  CHECK(hotkeys.status()[0].ok && hotkeys.status()[1].error == "Refused");
  press("a");
  loop.drain();
  CHECK_EQ(triggered.size(), size_t{1});
}

// The real thing, for a moment and without watching any key.
void testRealHook()
{
  const auto hook = createKeyboardHook([](const KeyPress&) {});
  if (!hook) {
    std::printf("note: no keyboard hook here\n");
    return;
  }
  CHECK(hook->installed());
  CHECK(keyForCharacter(U'a') == 'A' && characterOfKey('A') == "A" && characterOfKey(0x70).empty());
}

} // namespace

void servicestest::runHotkeysTests()
{
  testMatcher();
  testFilter();
  testCaptureRules();
  testService();
  testLinux();
  testRealHook();
}
