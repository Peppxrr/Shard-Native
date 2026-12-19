// The fake services behind page development, and the pure list logic.
#include "tests.h"

#include "services/capture_model.h"
#include "services/fake_services.h"
#include "services/hotkey_rules.h"
#include "services/image_file.h"
#include "services/library_query.h"
#include "services/text.h"

#include <filesystem>

using namespace shard::ui::services;
using shard::contract::ClipRecord;

namespace {

void testSignals()
{
  Signal<int> signal;
  int total = 0;
  Subscription second;
  Subscription first = signal.subscribe([&](int value) {
    total += value;
    second.reset(); // unsubscribing another handler while emitting
  });
  second = signal.subscribe([&](int value) { total += value * 100; });
  signal.emit(1);
  CHECK_EQ(total, 1);
  first.reset();
  signal.emit(1);
  CHECK_EQ(total, 1);

  Subscription orphan;
  {
    Signal<> shortLived;
    orphan = shortLived.subscribe([] {});
  }
  orphan.reset(); // the signal is gone already
}

void testText()
{
  CHECK_EQ(lowerText("ÄÖÜ Straße ŻÓŁĆ ПРИВЕТ"), std::string("äöü straße żółć привет"));
  CHECK_EQ(withThousands(0), std::string("0"));
  CHECK_EQ(withThousands(1234567), std::string("1,234,567"));
  CHECK_EQ(extension("C:\\a.b\\Clip.MP4"), std::string("mp4"));
  CHECK_EQ(extension("/tmp/a.b/clip"), std::string());
  CHECK_EQ(isoTimestamp(0), std::string("1970-01-01T00:00:00.000Z"));
  CHECK_EQ(fileTimestamp(1765893909123), std::string("2025-12-16T14-05-09-123Z"));
  CHECK_EQ(sanitizeUtf8("ok\xff\xc3"), std::string("ok\xef\xbf\xbd\xef\xbf\xbd"));

  const shardtest::TempDir temp;
  const std::string path = joinPath(fromPath(temp.path), "Überschrift 日本.txt");
  std::string error;
  CHECK(writeFileAtomic(path, "one", error));
  CHECK(writeFileAtomic(path, "two", error));
  CHECK_EQ(readTextFile(path).value_or(""), std::string("two"));
  CHECK(!readTextFile(path, 2));
  CHECK_EQ(std::distance(std::filesystem::directory_iterator(temp.path), {}), 1);
}

ClipRecord clip(const char* id, std::optional<std::string> game, const char* source, double at, double ms, double bytes)
{
  ClipRecord record;
  record.id = id;
  record.path = std::string("C:\\clips\\") + id + ".mp4";
  record.game = std::move(game);
  record.source = source;
  record.createdAt = at;
  record.durationMs = ms;
  record.sizeBytes = bytes;
  return record;
}

void testQuery()
{
  std::vector<ClipRecord> clips = {
      clip("a", "Zeta", "clip", 300, 30000, 10),
      clip("b", "alpha", "clip", 200, 60000, 30),
      clip("c", std::nullopt, "recording", 100, 90000, 20),
      clip("d", std::nullopt, "clip", 400, 1000, 5),
  };
  clips[1].protectedClip = 1;
  const auto dates = [](double at) { return at == 100 ? std::string("5 Jan 2026") : std::string("9 Mar 2026"); };
  const auto ids = [&](const ClipQuery& query) {
    std::string out;
    for (const size_t index : queryClips(clips, query, dates))
      out += clips[index].id;
    return out;
  };
  CHECK_EQ(ids({}), std::string("dabc"));
  CHECK_EQ(ids({ClipSource::All, "", "", ClipSort::Oldest}), std::string("cbad"));
  CHECK_EQ(ids({ClipSource::All, "", "", ClipSort::Favorites}), std::string("bdac"));
  CHECK_EQ(ids({ClipSource::All, "", "", ClipSort::Longest}), std::string("cbad"));
  CHECK_EQ(ids({ClipSource::All, "", "", ClipSort::Largest}), std::string("bcad"));
  CHECK_EQ(ids({ClipSource::All, "", "", ClipSort::Game}), std::string("bdca"));
  CHECK_EQ(ids({ClipSource::All, "", "", ClipSort::Longest, true}), std::string("dabc"));
  CHECK_EQ(ids({ClipSource::All, "", "", ClipSort::Largest, true}), std::string("dacb"));
  CHECK_EQ(ids({ClipSource::All, "", "", ClipSort::Game, true}), std::string("acdb"));
  CHECK_EQ(ids({ClipSource::Recordings, "", ""}), std::string("c"));
  CHECK_EQ(ids({ClipSource::Favorites, "", ""}), std::string("b"));
  CHECK_EQ(ids({ClipSource::All, "Zeta", ""}), std::string("a"));
  CHECK_EQ(ids({ClipSource::All, "", "  ALPHA "}), std::string("b"));
  CHECK_EQ(ids({ClipSource::All, "", "jan"}), std::string("c"));
  CHECK_EQ(ids({ClipSource::All, "", "desktop"}), std::string("d"));
  CHECK(!ClipQuery{}.filtered());
  CHECK((ClipQuery{ClipSource::All, "", "x"}.filtered()));

  const auto counts = countClips(clips);
  CHECK_EQ(counts.all, 4);
  CHECK_EQ(counts.clips, 3);
  CHECK_EQ(counts.recordings, 1);
  CHECK_EQ(counts.favorites, 1);
  CHECK_EQ(counts.totalBytes, 65.0);
  CHECK((clipGames(clips) == std::vector<std::string>{"alpha", "Zeta"}));

  CHECK_EQ(formatClipDuration(65400), std::string("1:05"));
  CHECK_EQ(formatClipDuration(3600000), std::string("60:00"));
  CHECK_EQ(formatClipSize(1536.0 * 1024 * 1024), std::string("1.5 GB"));
  CHECK_EQ(formatClipSize(2.25 * 1024 * 1024), std::string("2.2 MB"));
  CHECK_EQ(formatClipSize(900), std::string("1 KB"));
  CHECK_EQ(relativeAge(9000), std::string("just now"));
  CHECK_EQ(relativeAge(59 * 60000), std::string("59m ago"));
  CHECK_EQ(relativeAge(24 * 3600000.0), std::string());
  CHECK_EQ(savedClipNotice(60), std::string("Saved last minute"));
  CHECK_EQ(savedClipNotice(300), std::string("Saved last 5 minutes"));
  CHECK_EQ(savedClipNotice(45), std::string("Saved last 45 seconds"));
}

void testHotkeyRules()
{
  CHECK_EQ(normalizeAccelerator("Shift + Control+F8"), normalizeAccelerator("ctrl+shift+f8"));
  const auto hotkeys = shard::contract::defaultSettings().hotkeys;
  CHECK_EQ(hotkeyConflict(hotkeys, "f9", "record"), std::string("Save last 5 minutes"));
  CHECK_EQ(hotkeyConflict(hotkeys, "F10", "record"), std::string());
  CHECK_EQ(hotkeyConflict(hotkeys, "", "record"), std::string());
  CHECK_EQ(modifierText({true, true, true, true}), std::string("Ctrl+Alt+Shift+"));
  CHECK_EQ(virtualKeyName(0x77), std::string("F8"));
  CHECK_EQ(virtualKeyName(0x26), std::string("Up"));
  CHECK_EQ(virtualKeyName(0xa2), std::string());
  CHECK(isModifierKey(0xa2));
}

void testPng()
{
  const auto png = encodePng(fakeFrame(3, 0, 32, 18));
  CHECK(png.size() > 60);
  CHECK(png.size() > 60 && png[1] == 'P' && png[25] == 6);
  CHECK(encodePng({4, 4, {}}).empty());
  const auto scaled = scaleToFit(fakeFrame(3, 0, 320, 180), 138, 90);
  CHECK_EQ(scaled.width, 138);
  CHECK_EQ(scaled.height, 78);
  CHECK_EQ(scaleToFit(fakeFrame(3, 0, 32, 18), 138, 90).width, 32);
}

void testFake()
{
  servicestest::TestLoop loop;
  std::string sampleDirectory;
  {
    const auto services = createFakeServices({FakeScenario::Replay, loop.executor(), "", 1765893909123.0});
    int statusEvents = 0, lines = 0;
    const auto core = services->core().statusChanged.subscribe([&](const CoreStatus&) { ++statusEvents; });
    const auto console = services->diagnostics().consoleLines.subscribe(
        [&](const std::vector<shard::contract::DevConsoleLine>& batch) { lines += static_cast<int>(batch.size()); });
    services->start();
    loop.drain();
    CHECK(statusEvents > 0);
    CHECK(lines > 2);
    CHECK(services->capture().status().replayActive);
    CHECK_EQ(services->library().clips().size(), size_t{200});
    CHECK(clipGames(services->library().clips()).size() >= 4);
    for (const auto& entry : services->library().clips())
      CHECK(entry.thumb.empty() || std::filesystem::exists(toPath(entry.thumb)));
    sampleDirectory = fromPath(toPath(services->library().clips().front().thumb).parent_path());

    // Results never arrive inside the call.
    bool saved = false;
    std::string notice;
    const auto added = services->library().clipAdded.subscribe([&](const ClipAdded& clip) { notice = clip.notice; });
    services->capture().saveClip(60, [&](Status result) { saved = result.ok(); });
    CHECK(!saved);
    loop.drain();
    CHECK(saved);
    CHECK_EQ(notice, std::string("Saved last minute"));
    CHECK_EQ(services->library().clips().size(), size_t{201});

    std::string error;
    services->library().rename(services->library().clips().front().id, "bad/name",
                               [&](Result<ClipRecord> result) { error = result.error(); });
    loop.drain();
    CHECK(!error.empty());

    services->capture().toggleRecording();
    loop.drain();
    CHECK(services->capture().status().recording);
    services->tick(5);
    services->capture().toggleRecording();
    loop.drain();
    CHECK(!services->capture().status().recording);
    CHECK_EQ(services->library().clips().front().source, std::string("recording"));

    for (const auto& name : fakeScenarioNames()) {
      services->setScenario(*fakeScenarioFromName(name));
      loop.drain();
      const auto& status = services->capture().status();
      if (name == "problems") {
        CHECK_EQ(status.notices.size(), size_t{2} + (status.latest->cause != "ok"));
        CHECK(!bufferLoss(status).empty() && status.recording);
        CHECK(services->storage().status().reason == "needs-review");
      }
      CHECK_EQ(status.saving, name == "desktop");
      CHECK_EQ(status.subject.icon.empty(), status.subject.kind != "game");
      if (status.replayActive)
        CHECK(status.maxSeconds >= status.bufferedSeconds && status.subject.width > 0);
    }
    CHECK(services->library().clips().empty()); // the last one is "empty"
    CHECK(!fakeScenarioFromName("nope"));

    services->setScenario(FakeScenario::CoreFailed);
    bool failed = false;
    services->games().list([&](const auto& result) { failed = !result.ok(); });
    loop.drain();
    CHECK(failed);

    // A reply that is still queued when the services go must not run.
    services->capture().listMonitors([&](const auto&) { CHECK(false); });
  }
  loop.drain();
  CHECK(!std::filesystem::exists(toPath(sampleDirectory)));
}

} // namespace

void servicestest::runFacadeTests()
{
  testSignals();
  testText();
  testQuery();
  testHotkeyRules();
  testPng();
  testFake();
}
