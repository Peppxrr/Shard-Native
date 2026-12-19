// The Settings page without its elements: the draft, search, the columns and
// what the buttons change.
#include "test_util.h"

#include "app/pages/settings/color_picker.h"
#include "app/pages/settings/logic.h"

#include <RmlUi/Core/Input.h>

#include <cmath>

using namespace shard;
using namespace shard::ui::app::settings;

namespace {

void testDraft()
{
  Draft draft(contract::makeDefaultSettings());
  CHECK(!draft.dirty());
  const bool tray = draft.value().app.minimizeToTray;
  draft.edit([&](contract::Settings& s) { s.app.minimizeToTray = !tray; });
  CHECK(draft.dirty());
  CHECK_EQ(draft.saved().app.minimizeToTray, tray);
  // Back to what is saved is not a change any more.
  draft.edit([&](contract::Settings& s) { s.app.minimizeToTray = tray; });
  CHECK(!draft.dirty());

  draft.edit([](contract::Settings& s) { s.storage.limitGb = 77; });
  draft.discard();
  CHECK(!draft.dirty());
  CHECK(draft.value().storage.limitGb != 77);

  // Length and memory of the replay buffer move together.
  const double memory = draft.value().replay.maxMb;
  draft.edit([](contract::Settings& s) { s.replay.maxSeconds = 7200; });
  CHECK(draft.value().replay.maxMb > memory);
}

void testSavedElsewhere()
{
  Draft draft(contract::makeDefaultSettings());
  draft.edit([](contract::Settings& s) { s.storage.limitGb = 77; });
  contract::Settings theirs = draft.saved();
  theirs.app.developerConsole = true;
  theirs.storage.limitGb = 12;
  theirs.storage.deleteEdited = !theirs.storage.deleteEdited;
  draft.savedElsewhere(theirs);
  CHECK(draft.dirty());
  CHECK(draft.value().app.developerConsole);                                       // not touched here: follows
  CHECK_EQ(draft.value().storage.deleteEdited, theirs.storage.deleteEdited);       // also inside a group that was
  CHECK_EQ(draft.value().storage.limitGb, 77.0);                                   // touched here: stays

  // Typing goes on while a save is on its way.
  const contract::Settings request = draft.value();
  draft.edit([](contract::Settings& s) { s.exportSettings.targetMb = 33; });
  draft.savedAs(request, request);
  CHECK(draft.dirty());
  CHECK_EQ(draft.saved().storage.limitGb, 77.0);
  CHECK_EQ(draft.value().exportSettings.targetMb, 33.0);
  draft.savedAs(draft.value(), draft.value());
  CHECK(!draft.dirty());

  // A list is one value: the one from here wins as a whole.
  draft.edit([](contract::Settings& s) { s.hotkeys.push_back(newShortcut()); });
  contract::Settings other = draft.saved();
  other.hotkeys.clear();
  const size_t here = draft.value().hotkeys.size();
  draft.savedElsewhere(other);
  CHECK_EQ(draft.value().hotkeys.size(), here);
}

void testSearch()
{
  CHECK(matches("", "anything"));
  CHECK(matches("  ", "anything"));
  CHECK(matches("frame", "Frame rate"));
  CHECK(matches("rate FRAME", "Frame rate"));
  CHECK(!matches("frame size", "Frame rate"));
  CHECK(matches("\xc3\x9c" "ber", "\xc3\xbc" "ber")); // also beyond ASCII
  CHECK_EQ(sectionOr("audio"), std::string("audio"));
  CHECK_EQ(sectionOr("nonsense"), std::string("appearance"));
  CHECK_EQ(sectionOr("", ""), std::string());
}

void testColumns()
{
  CHECK_EQ(columnsFor(300), 1);
  CHECK_EQ(columnsFor(1039), 1);
  CHECK_EQ(columnsFor(1040), 2);
  CHECK_EQ(columnsFor(1560), 3);
  CHECK_EQ(columnsFor(2960), 3);
  CHECK_EQ(columnsFor(5000), 4);

  std::vector<Place> places;
  CHECK_EQ(flow({}, 2, 10, places), 0.f);
  // The third goes below the shorter first one, the wide one below both.
  const float height = flow({{1, 100}, {1, 200}, {1, 50}, {2, 40}}, 2, 10, places);
  CHECK_EQ(places.size(), size_t(4));
  CHECK_EQ(places[0].column, 0);
  CHECK_EQ(places[1].column, 1);
  CHECK_EQ(places[2].column, 0);
  CHECK_EQ(places[2].top, 110.f);
  CHECK_EQ(places[3].column, 0);
  CHECK_EQ(places[3].top, 210.f);
  CHECK_EQ(height, 250.f);
  // Where the first has grown since, the third stays below it.
  flow({{1, 300, 0}, {1, 200, 1}, {1, 50, 0}}, 2, 10, places);
  CHECK_EQ(places[2].column, 0);
  CHECK_EQ(places[2].top, 310.f);
  // A span wider than there are columns is as wide as there is.
  flow({{9, 10}}, 1, 10, places);
  CHECK_EQ(places[0].span, 1);
  // Next to a wide one.
  flow({{2, 100}, {1, 60}}, 3, 10, places);
  CHECK_EQ(places[1].column, 2);
  CHECK_EQ(places[1].top, 0.f);
}

void testQuality()
{
  contract::VideoSettings video;
  video.preset = "high";
  video.custom = false;
  video.width = video.height = video.bitrateKbps = 0;
  chooseQuality(video, "custom", {2560, 1440});
  CHECK(video.custom);
  CHECK_EQ(video.width, 2560);
  CHECK_EQ(video.height, 1440);
  CHECK_EQ(video.bitrateKbps, 16000);
  chooseQuality(video, "low", {});
  CHECK(!video.custom);
  CHECK_EQ(video.preset, std::string("low"));
  CHECK_EQ(video.width, 2560); // remembered for the next time
  video.width = 1280;
  chooseQuality(video, "custom", {2560, 1440});
  CHECK_EQ(video.width, 1280);
}

void testAudio()
{
  CHECK_EQ(normalizeApp("  Discord ", true), std::string("discord.exe"));
  CHECK_EQ(normalizeApp("\"C:\\Games\\Thing.EXE\"", true), std::string("thing.exe"));
  CHECK_EQ(normalizeApp("Discord", false), std::string("discord"));
  CHECK_EQ(normalizeApp("  ", true), std::string());

  contract::AudioSourceConfig app;
  app.kind = "process";
  setSourceApp(app, "Chat", true);
  CHECK_EQ(*app.window, std::string("::chat.exe"));
  CHECK_EQ(app.name, std::string("App: chat.exe"));
  CHECK_EQ(sourceApp(app), std::string("chat.exe"));
  setSourceApp(app, "", true);
  CHECK_EQ(sourceApp(app), std::string());

  std::vector<contract::AudioDeviceInfo> devices(3);
  devices[0].id = "default", devices[0].name = "Default output";
  devices[1].id = "speakers", devices[1].name = "Speakers";
  devices[2].id = "default", devices[2].name = "Default input", devices[2].isInput = true;

  std::vector<contract::AudioSourceConfig> sources;
  sources.push_back(*newSource(sources, "output", devices));
  CHECK_EQ(sources[0].id, std::string("default"));
  sources.push_back(*newSource(sources, "output", devices));
  CHECK_EQ(sources[1].name, std::string("Speakers"));
  CHECK(!newSource(sources, "output", devices));
  sources.push_back(*newSource(sources, "input", devices)); // the same id, but another kind
  CHECK_EQ(sources[2].name, std::string("Default input"));
  CHECK(!newSource(sources, "input", devices));
  CHECK(newSource(sources, "process", devices).has_value());

  // Both outputs are taken, so each only lists itself.
  CHECK_EQ(deviceChoices(sources, 0, devices).size(), size_t(1));
  sources.erase(sources.begin() + 1);
  CHECK_EQ(deviceChoices(sources, 0, devices).size(), size_t(2));
  // A device that is gone stays chosen.
  sources[0].id = "headset", sources[0].name = "Headset";
  const auto choices = deviceChoices(sources, 0, devices);
  CHECK_EQ(choices[0].value, std::string("headset"));
  CHECK_EQ(choices[0].label, std::string("Headset (unavailable)"));
}

void testShortcuts()
{
  contract::HotkeyEntry hotkey = newShortcut();
  CHECK(hotkey.id != newShortcut().id);
  CHECK_EQ(clipSeconds(hotkey), 60.0);
  setClipSeconds(hotkey, 89.6);
  CHECK_EQ(clipSeconds(hotkey), 90.0);
  setClipSeconds(hotkey, 0);
  CHECK_EQ(clipSeconds(hotkey), 1.0);

  std::vector<int> items = {1, 2, 3};
  moveItem(items, 0, -1);
  moveItem(items, 2, 1);
  CHECK(items == (std::vector<int>{1, 2, 3}));
  moveItem(items, 2, -1);
  CHECK(items == (std::vector<int>{1, 3, 2}));

  using namespace Rml::Input;
  CHECK_EQ(windowsKey(KI_A), 0x41u);
  CHECK_EQ(windowsKey(KI_9), 0x39u);
  CHECK_EQ(windowsKey(KI_F8), 0x77u);
  CHECK_EQ(windowsKey(KI_NUMPAD5), 0x65u);
  CHECK_EQ(windowsKey(KI_LCONTROL), 0xa2u);
  CHECK_EQ(windowsKey(KI_UNKNOWN), 0u);
}

void testStorage()
{
  policy::StorageStatus status;
  status.reclaimBytes = 1024.0 * 1024 * 1024 * 2;
  status.reclaimCount = 1;
  CHECK_EQ(removal(status), std::string("oldest clip (2.0 GB)"));
  status.reclaimCount = 12;
  status.reason = "needs-review";
  CHECK_EQ(storageNotice(status, false), std::string("Cleanup is paused. Getting under the limit deletes the 12 oldest clips (2.0 GB)."));
  CHECK(storageNotice(status, true) != storageNotice(status, false));
  status.reason = "within";
  CHECK_EQ(storageNotice(status, false), std::string());

  contract::StorageSettings a, b;
  b.clipsDir = "D:/Elsewhere"; // where clips go says nothing about cleanup
  CHECK(!storageRulesDiffer(a, b));
  b.limitGb = a.limitGb + 1;
  CHECK(storageRulesDiffer(a, b));
}

void testColors()
{
  CHECK_EQ(parseHex("#85DCC4").value_or(""), std::string("#85dcc4"));
  CHECK_EQ(parseHex(" 8dc ").value_or(""), std::string("#88ddcc"));
  CHECK(!parseHex("#85dcc"));
  CHECK(!parseHex("red"));
  for (const char* hex : {"#000000", "#ffffff", "#ff0000", "#00ff00", "#0000ff", "#85dcc4", "#123456", "#fedcba", "#7f7f7f"})
    CHECK_EQ(toHex(toHsv(hex)), std::string(hex));
  CHECK(std::abs(toHsv("#0000ff").hue - 240) < 0.01);
}

} // namespace

int main()
{
  testDraft();
  testSavedElsewhere();
  testSearch();
  testColumns();
  testQuality();
  testAudio();
  testShortcuts();
  testStorage();
  testColors();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
