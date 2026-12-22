// The Settings page in the app shell with the sample services, through the
// mouse and the keyboard.
//
//   test_settings_page [folder]   also writes pictures of what it opened
#include "page_test.h"

#include "services/text.h"
#include "shard/policy/replay_policy.h"
#include "widgets/control.h"
#include "widgets/dom.h"

#include <chrono>
#include <cmath>

using namespace pagetest;
using namespace Rml::Input;

namespace {

const contract::Settings& saved() { return app::services().settings().get(); }
bool dirty(Runtime& ui) { return visible(ui, ".save-bar"); }
// A message at the bottom right must not cover the buttons of the bar.
void checkMessagesAbove(Runtime& ui)
{
  app::services().system().toast.emit({services::ToastKind::Error, "The recordings drive is full.", ""});
  ui.step(0.05);
  const auto message = dom::rectOf(uitest::find(ui, ".toast:last-child")), bar = dom::rectOf(uitest::find(ui, ".save-bar"));
  CHECK(bar.height > 30 && message.height > 30);
  CHECK(message.y + message.height <= bar.y);
  picture(ui, "message-above-bar");
}
std::string section(Runtime& ui) { return uitest::attribute(ui, "[data-shard-page=\"settings\"]", "data-shard-section"); }
std::string page(Runtime& ui) { return ui.document()->GetAttribute<Rml::String>("data-page", ""); }
bool dialog(Runtime& ui) { return visible(ui, ".modal__panel"); }

void discard(Runtime& ui)
{
  static bool checked = false;
  if (dirty(ui) && !std::exchange(checked, true))
    checkMessagesAbove(ui);
  if (dirty(ui))
    click(ui, "#discard");
  ui.step(0.1);
  CHECK(!dirty(ui));
}

// Over what a field holds.
void retype(Runtime& ui, const std::string& field, const std::string& text)
{
  click(ui, field + " input");
  uitest::key(ui, KI_A, KM_CTRL);
  uitest::type(ui, text);
}

void testLayout(Runtime& ui, int columns)
{
  Rml::ElementList groups;
  ui.document()->QuerySelectorAll(groups, ".groups");
  CHECK_EQ(groups.size(), size_t(8));
  for (Rml::Element* group : groups) {
    const dom::Rect frame = dom::rectOf(group);
    std::vector<dom::Rect> cards;
    for (int i = 0; i < group->GetNumChildren(); ++i)
      if (group->GetChild(i)->IsVisible())
        cards.push_back(dom::rectOf(group->GetChild(i)));
    for (size_t a = 0; a < cards.size(); ++a) {
      CHECK(cards[a].x >= frame.x - 1 && cards[a].right() <= frame.right() + 1 && cards[a].bottom() <= frame.bottom() + 1);
      CHECK(cards[a].width > frame.width / static_cast<float>(columns) - 60);
      for (size_t b = 0; b < a; ++b)
        CHECK(cards[a].x >= cards[b].right() || cards[b].x >= cards[a].right() || cards[a].y >= cards[b].bottom() || cards[b].y >= cards[a].bottom());
    }
  }
  // No control reaches out of its row, at any width.
  Rml::ElementList rows;
  ui.document()->QuerySelectorAll(rows, ".row");
  for (Rml::Element* row : rows) {
    if (!row->IsVisible(true))
      continue;
    const dom::Rect frame = dom::rectOf(row);
    for (int i = 0; i < row->GetNumChildren(); ++i) {
      const dom::Rect part = dom::rectOf(row->GetChild(i));
      if (row->GetChild(i)->IsVisible() && !row->GetChild(i)->IsClassSet("themes") && (part.x < frame.x - 1 || part.right() > frame.right() + 1)) {
        CHECK(false);
        std::fprintf(stderr, "  %s in the row \"%s\"\n", row->GetChild(i)->GetAddress().c_str(), dom::trimmed(dom::textOf(row)).substr(0, 60).c_str());
      }
    }
  }
}

// A wide window keeps two columns of a readable width, in the middle.
void testCentred(Runtime& ui)
{
  // Inside the padding, left of the scroll bar.
  Rml::Element* scroll = uitest::find(ui, "#settings-scroll");
  const Rml::Box& box = scroll->GetBox();
  const float inside = scroll->GetAbsoluteOffset(Rml::BoxArea::Padding).x;
  const float left = inside + box.GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Left);
  const float right = inside + scroll->GetClientWidth() - box.GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Right);
  Rml::ElementList sections;
  ui.document()->QuerySelectorAll(sections, ".settings-section");
  CHECK_EQ(sections.size(), size_t(8));
  for (Rml::Element* section : sections) {
    const dom::Rect frame = dom::rectOf(section);
    CHECK(frame.width < right - left - 400);
    CHECK(std::abs((frame.x - left) - (right - frame.right())) < 2);
  }
}

void testSections(Runtime& ui)
{
  for (const char* id : {"storage", "capture", "app", "appearance"}) {
    click(ui, std::string("#settings-nav [data-section=\"") + id + "\"]");
    ui.step(0.02);
    CHECK_EQ(section(ui), std::string(id));
    CHECK(has(ui, std::string("#settings-nav [data-section=\"") + id + "\"]", "aria-current"));
  }
  // Scrolling moves the list along.
  Rml::Element* scroll = uitest::find(ui, "#settings-scroll");
  scroll->SetScrollTop(scroll->GetScrollHeight());
  ui.step(0.05);
  ui.step(0.05);
  CHECK_EQ(section(ui), std::string("app"));
  app::openSettings("video"); // from another part of the app
  ui.step(0.05);
  ui.step(0.05);
  CHECK_EQ(section(ui), std::string("video"));
}

// A long page that looks itself over before every frame.
void testCost(Runtime& ui)
{
  Rml::Element* scroll = uitest::find(ui, "#settings-scroll");
  const auto start = std::chrono::steady_clock::now();
  constexpr int kFrames = 60;
  for (int i = 0; i < kFrames; ++i) {
    scroll->SetScrollTop(static_cast<float>(i * 40));
    ui.step(0.016);
  }
  const double each = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / kFrames;
  std::printf("settings: %.1f ms per scrolled frame (drawn on the CPU)\n", each);
  CHECK(each < 200); // machines differ
}

void testDraft(Runtime& ui)
{
  const bool tray = saved().app.minimizeToTray;
  CHECK(!dirty(ui));
  click(ui, "#set-tray");
  CHECK(dirty(ui));
  CHECK_EQ(saved().app.minimizeToTray, tray);
  picture(ui, "unsaved");
  click(ui, "#set-tray"); // as it was
  CHECK(!dirty(ui));

  click(ui, "#set-tray");
  discard(ui);
  CHECK_EQ(isChecked(uitest::find(ui, "#set-tray")), tray);

  click(ui, "#set-tray");
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);
  CHECK(!dirty(ui));
  CHECK_EQ(saved().app.minimizeToTray, !tray);

  // The length of the buffer and its memory go together.
  const double memory = saved().replay.maxMb;
  retype(ui, "#set-length", "2h");
  CHECK(dirty(ui));
  click(ui, "#save");
  ui.step(0.1);
  CHECK_EQ(saved().replay.maxSeconds, 7200.0);
  CHECK(saved().replay.maxMb > memory);
  CHECK_EQ(std::stod(uitest::attribute(ui, "#set-memory", "value")), std::round(saved().replay.maxMb));
}

void testValidation(Runtime& ui)
{
  retype(ui, "#set-limit", "5000");
  uitest::key(ui, KI_TAB);
  CHECK_EQ(uitest::attribute(ui, "#set-limit", "data-shard-state"), std::string("invalid"));
  click(ui, "#set-tray"); // something else to save
  CHECK(dirty(ui));
  CHECK(has(ui, "#save", "disabled"));
  picture(ui, "invalid");
  const bool tray = saved().app.minimizeToTray;
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);
  CHECK_EQ(saved().app.minimizeToTray, tray);

  // A field that is switched off says nothing any more.
  click(ui, "#set-cleanup");
  ui.step(0.05);
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);
  CHECK(!dirty(ui));
  CHECK_EQ(saved().app.minimizeToTray, !tray);
  click(ui, "#set-cleanup");
  ui.step(0.05);
  CHECK(uitest::attribute(ui, "#set-limit", "data-shard-state") != "invalid");
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);

  retype(ui, "#set-limit", "abc");
  uitest::key(ui, KI_TAB);
  click(ui, "#set-tray");
  discard(ui);
  CHECK(uitest::attribute(ui, "#set-limit", "data-shard-state") != "invalid");
}

void testLeaving(Runtime& ui)
{
  const bool tray = saved().app.minimizeToTray;
  click(ui, "#set-tray");
  click(ui, "[data-shard-nav=\"games\"]");
  ui.step(0.1);
  CHECK(dialog(ui));
  picture(ui, "leaving");
  CHECK_EQ(page(ui), std::string("settings"));
  CHECK(press(ui, "Cancel"));
  CHECK_EQ(page(ui), std::string("settings"));
  CHECK(dirty(ui));

  click(ui, "[data-shard-nav=\"games\"]");
  ui.step(0.1);
  CHECK(press(ui, "Discard changes"));
  CHECK_EQ(page(ui), std::string("games"));
  CHECK_EQ(saved().app.minimizeToTray, tray);

  ui.router().go("settings");
  ui.step(0.1);
  click(ui, "#set-tray");
  ui.router().back();
  ui.step(0.1);
  CHECK(press(ui, "Save changes"));
  CHECK_EQ(page(ui), std::string("games"));
  CHECK_EQ(saved().app.minimizeToTray, !tray);

  // Quitting asks as well, once.
  ui.router().go("settings");
  ui.step(0.1);
  int quits = 0;
  CHECK(ui.router().mayQuit([&] { ++quits; }));
  CHECK_EQ(quits, 1);
  click(ui, "#set-tray");
  CHECK(!ui.router().mayQuit([&] { ++quits; }));
  CHECK(!ui.router().mayQuit([&] { ++quits; }));
  ui.step(0.1);
  CHECK_EQ(uitest::count(ui, ".modal__panel"), 1);
  CHECK(press(ui, "Discard changes"));
  ui.step(0.1);
  CHECK_EQ(quits, 2);
  CHECK(!dirty(ui));
}

void testSearch(Runtime& ui)
{
  retype(ui, "#settings-search", "frame rate");
  ui.step(0.05);
  CHECK(visible(ui, "#set-fps-choice"));
  CHECK(!visible(ui, "#set-tray"));
  CHECK(has(ui, "#settings-nav [data-section=\"audio\"]", "data-empty"));
  picture(ui, "search");
  uitest::key(ui, KI_RETURN);
  ui.step(0.05);
  CHECK(visible(ui, "#set-tray"));
  CHECK(uitest::focused(ui).ends_with("#set-fps-choice"));
  CHECK_EQ(uitest::attribute(ui, "#settings-search", "value"), std::string());

  // A group name brings its rows, a word that is only in the text of one row
  // brings that row.
  retype(ui, "#settings-search", "replay buffer");
  ui.step(0.05);
  CHECK(visible(ui, "#set-length") && visible(ui, "#set-memory") && visible(ui, "#set-delay"));
  CHECK(!visible(ui, "#set-monitor"));
  retype(ui, "#settings-search", "nothing like this");
  ui.step(0.05);
  CHECK(visible(ui, "[data-shard-slot=\"settings-search-results\"]"));
  uitest::key(ui, KI_ESCAPE);
  ui.step(0.05);
  CHECK(visible(ui, "#set-monitor"));
  CHECK(!visible(ui, "[data-shard-slot=\"settings-search-results\"]"));
}

void testVideo(Runtime& ui)
{
  CHECK(!visible(ui, "#set-bitrate"));
  click(ui, "#set-quality [value=\"custom\"]");
  CHECK(visible(ui, "#set-bitrate") && visible(ui, "#set-width"));
  picture(ui, "custom-quality");
  retype(ui, "#set-bitrate", "12.5");
  click(ui, "#set-fps-choice [value=\"other\"]");
  CHECK(visible(ui, "#set-fps"));
  retype(ui, "#set-fps", "75");
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);
  CHECK(saved().video.custom);
  CHECK_EQ(saved().video.bitrateKbps, 12500);
  CHECK_EQ(saved().video.fps, 75);
  click(ui, "#set-quality [value=\"medium\"]");
  click(ui, "#set-fps-choice [value=\"60\"]");
  CHECK(!visible(ui, "#set-fps"));
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);
  CHECK_EQ(saved().video.fps, 60);
  CHECK(!saved().video.custom);
}

void testThemes(Runtime& ui)
{
  // One row, however many there are.
  Rml::ElementList items;
  ui.document()->QuerySelectorAll(items, ".themes__item");
  std::erase_if(items, [](Rml::Element* item) { return !item->IsVisible(); });
  CHECK(items.size() >= 7);
  for (Rml::Element* item : items)
    CHECK_EQ(dom::rectOf(item).y, dom::rectOf(items.front()).y);
  click(ui, "[data-theme-id=\"sample\"]");
  ui.step(0.1);
  CHECK(!dirty(ui)); // applies at once
  CHECK_EQ(saved().appearance.theme, std::string("sample"));
  CHECK(visible(ui, "#theme-options .color-button"));
  picture(ui, "theme-options");
  // Broken themes cannot be chosen.
  click(ui, "[data-theme-id=\"neon-grid\"]");
  CHECK_EQ(saved().appearance.theme, std::string("sample"));

  click(ui, "#theme-options .color-button");
  ui.step(0.1);
  CHECK(visible(ui, ".color-picker"));
  picture(ui, "color");
  click(ui, "#color-hex");
  uitest::key(ui, KI_A, KM_CTRL);
  uitest::type(ui, "#ff8800");
  uitest::key(ui, KI_ESCAPE);
  ui.step(0.1);
  CHECK(!visible(ui, ".color-picker"));
  CHECK(dom::textOf(uitest::find(ui, "#theme-options .color-button")).find("#ff8800") != std::string::npos);

  retype(ui, "#theme-search", "paper");
  ui.step(0.05);
  CHECK_EQ(uitest::count(ui, ".theme__picture"), 1);
  uitest::key(ui, KI_ESCAPE);
  click(ui, "[data-theme-id=\"default\"]");
  ui.step(0.1);
}

void testAudio(Runtime& ui)
{
  const auto row = [](size_t index) { return "#sources [data-index=\"" + std::to_string(index) + "\"] "; };
  const size_t count = saved().audioSources.size();
  CHECK_EQ(count, size_t(3));
  // Turning a source on or off is the one change that does not wait.
  const bool on = saved().audioSources[1].enabled;
  click(ui, row(1) + "shard-switch");
  ui.step(0.1);
  CHECK_EQ(saved().audioSources[1].enabled, !on);
  CHECK(!dirty(ui));
  click(ui, row(1) + "shard-switch");
  ui.step(0.1);

  click(ui, row(0) + "[data-field=\"more\"]");
  CHECK(press(ui, "Move down"));
  CHECK(dirty(ui));
  click(ui, row(2) + "[data-field=\"more\"]");
  CHECK(press(ui, "Remove"));
  ui.step(0.05);
  CHECK(!uitest::find(ui, row(2)));
  click(ui, "#add-source");
  ui.step(0.1);
  picture(ui, "add-source");
  CHECK(press(ui, "App audio"));
  ui.step(0.05);
  click(ui, row(2) + "[data-field=\"app\"]");
  uitest::type(ui, "Discord");
  CHECK_EQ(uitest::attribute(ui, row(2) + "[data-field=\"app\"]", "value"), std::string("Discord")); // not while typing
  uitest::key(ui, KI_RETURN);
  CHECK_EQ(uitest::attribute(ui, row(2) + "[data-field=\"app\"]", "value"), std::string(app::services().system().platform() == "linux" ? "discord" : "discord.exe"));
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);
  CHECK_EQ(saved().audioSources.size(), count);
  CHECK_EQ(saved().audioSources[0].kind, std::string("input"));
  // No more than there are tracks.
  CHECK(!uitest::find(ui, "#add-source")->HasAttribute("disabled"));
  for (size_t i = count; i < static_cast<size_t>(policy::kMaxAudioSources); ++i) {
    click(ui, "#add-source");
    ui.step(0.1);
    CHECK(press(ui, "App audio"));
    ui.step(0.05);
  }
  CHECK(uitest::find(ui, "#add-source")->HasAttribute("disabled"));
  for (size_t i = policy::kMaxAudioSources; i-- > count;) {
    click(ui, row(i) + "[data-field=\"more\"]");
    CHECK(press(ui, "Remove"));
    ui.step(0.05);
  }
  CHECK(!uitest::find(ui, "#add-source")->HasAttribute("disabled") && !dirty(ui));
  CHECK(saved().audioSources[2].window.value_or("").starts_with("::discord"));

  // A click into the field lists the running programs, typing searches them.
  const std::string field = row(2) + "[data-field=\"app\"]";
  const auto rows = [&] { return uitest::count(ui, ".suggest .menu__item"); };
  click(ui, field);
  ui.step(0.2);
  const int all = rows();
  CHECK(all >= 6);
  picture(ui, "programs");
  uitest::type(ui, "late"); // only in the title of a window
  ui.step(0.05);
  CHECK_EQ(uitest::attribute(ui, field, "value"), std::string("late")); // over what was there
  CHECK_EQ(rows(), 2);
  picture(ui, "programs-search");
  uitest::key(ui, KI_RETURN);
  ui.step(0.05);
  CHECK_EQ(uitest::attribute(ui, field, "value"), std::string("musicplayer.exe"));
  CHECK_EQ(rows(), 0);
  CHECK(dirty(ui));
  click(ui, row(2) + "[data-field=\"pick\"]");
  ui.step(0.2);
  CHECK_EQ(rows(), all);
  click(ui, ".suggest .menu__item:nth-child(2)");
  ui.step(0.05);
  CHECK_EQ(uitest::attribute(ui, field, "value"), std::string("chat.exe"));
  click(ui, field);
  ui.step(0.2);
  click(ui, row(2) + "[data-field=\"pick\"]"); // closes it again
  CHECK_EQ(rows(), 0);
  discard(ui);
}

void testShortcuts(Runtime& ui)
{
  using Kind = services::HotkeyCapture::Kind;
  const auto row = [](size_t index) { return "#shortcuts [data-index=\"" + std::to_string(index) + "\"] "; };
  const auto before = saved().hotkeys;
  CHECK(before.size() >= 2);
  click(ui, row(0) + "[data-field=\"keys\"]");
  ui.step(0.05);
  CHECK(uitest::find(ui, row(0) + ".shortcut__keys--open") != nullptr);
  fakes().simulateKey({Kind::Pressing, "Ctrl+", ""});
  ui.step(0.05);
  CHECK(dom::textOf(uitest::find(ui, row(0) + "[data-field=\"keys\"]")).find("Ctrl+") != std::string::npos);
  picture(ui, "capturing");
  // Keys go to the new shortcut meanwhile.
  uitest::key(ui, KI_S, KM_CTRL);
  fakes().simulateKey({Kind::Captured, "Ctrl+Alt+K", ""});
  ui.step(0.05);
  CHECK(dirty(ui));
  CHECK_EQ(uitest::attribute(ui, row(0) + "shard-keys", "keys"), std::string("Ctrl+Alt+K"));

  // Keys another shortcut has are refused.
  click(ui, row(1) + "[data-field=\"keys\"]");
  fakes().simulateKey({Kind::Captured, "Ctrl+Alt+K", ""});
  ui.step(0.05);
  CHECK_EQ(uitest::attribute(ui, row(1) + "shard-keys", "keys"), before[1].accelerator);
  CHECK(visible(ui, row(1) + ".row__problem"));
  picture(ui, "conflict");

  // Escape, and a click anywhere else, leave everything as it was.
  click(ui, row(1) + "[data-field=\"keys\"]");
  uitest::key(ui, KI_ESCAPE);
  ui.step(0.05);
  CHECK(!uitest::find(ui, ".shortcut__keys--open") || !visible(ui, ".shortcut__keys--open"));
  click(ui, row(1) + "[data-field=\"keys\"]");
  click(ui, "[data-section=\"hotkeys\"] h1");
  ui.step(0.05);
  CHECK(!visible(ui, ".shortcut__keys--open"));

  click(ui, "#add-shortcut");
  ui.step(0.05);
  CHECK(visible(ui, row(before.size()) + ".shortcut__keys--open")); // asks for keys right away
  fakes().simulateKey({Kind::Captured, "F7", ""});
  ui.step(0.05);
  ui.step(0.02); // the key that ended it is kept from the page as well
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);
  CHECK_EQ(saved().hotkeys.size(), before.size() + 1);
  CHECK_EQ(saved().hotkeys.back().accelerator, std::string("F7"));
  CHECK_EQ(saved().hotkeys.front().accelerator, std::string("Ctrl+Alt+K"));

  click(ui, row(before.size()) + "[data-field=\"more\"]");
  CHECK(press(ui, "Remove"));
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);
  CHECK_EQ(saved().hotkeys.size(), before.size());
}

void testApp(Runtime& ui)
{
  // These ask first; until then the switch shows what is true.
  const bool priority = isChecked(uitest::find(ui, "#set-priority"));
  click(ui, "#set-priority");
  ui.step(0.1);
  CHECK(dialog(ui));
  CHECK_EQ(isChecked(uitest::find(ui, "#set-priority")), priority);
  picture(ui, "priority");
  CHECK(press(ui, "Cancel"));
  CHECK_EQ(isChecked(uitest::find(ui, "#set-priority")), priority);
  CHECK(!dirty(ui));
  click(ui, "#set-priority");
  ui.step(0.1);
  CHECK(press(ui, priority ? "Turn off" : "Turn on"));
  CHECK(uitest::waitFor(ui, [&] { return isChecked(uitest::find(ui, "#set-priority")) != priority; }));

  const bool acceleration = saved().app.hardwareAcceleration;
  click(ui, "#set-acceleration");
  ui.step(0.1);
  CHECK(press(ui, "Cancel"));
  CHECK_EQ(saved().app.hardwareAcceleration, acceleration);

  const bool startup = saved().app.startWithWindows;
  click(ui, "#set-startup");
  ui.step(0.1);
  CHECK_EQ(saved().app.startWithWindows, !startup);
  CHECK(!dirty(ui));

  CHECK(!visible(ui, ".console-launcher"));
  click(ui, "#set-console");
  uitest::key(ui, KI_S, KM_CTRL);
  ui.step(0.1);
  CHECK(visible(ui, ".console-launcher"));
  picture(ui, "launcher");

  click(ui, "#export-diagnostics");
  ui.step(0.1);
  picture(ui, "diagnostics");
  CHECK(dom::textOf(uitest::find(ui, "[data-shard-slot=\"diagnostics-export\"]")).find(".zip") != std::string::npos);
}

void testUpdates(Runtime& ui)
{
  CHECK(visible(ui, ".update-notice"));
  ui.router().go("games");
  uitest::click(ui, ".update-notice__open");
  ui.step(0.1);
  CHECK_EQ(page(ui), std::string("settings"));
  CHECK_EQ(section(ui), std::string("app"));
  Rml::ElementList buttons;
  const auto labels = [&] {
    std::string all;
    buttons.clear();
    uitest::find(ui, ".update__buttons")->QuerySelectorAll(buttons, "button");
    for (Rml::Element* e : buttons)
      if (e->IsVisible(true))
        all += (all.empty() ? "" : ", ") + dom::trimmed(dom::textOf(e));
    return all;
  };
  CHECK_EQ(labels(), std::string("Download update"));
  const auto press = [&](const std::string& label) {
    labels();
    for (Rml::Element* e : buttons)
      if (e->IsVisible(true) && dom::trimmed(dom::textOf(e)) == label) {
        e->ScrollIntoView(false);
        ui.step(0.02);
        uitest::clickAt(ui, uitest::centre(e));
        ui.step(0.05);
        return;
      }
    CHECK(false);
  };
  press("Download update");
  CHECK_EQ(labels(), std::string("Update & restart, Install on next launch"));
  press("Install on next launch");
  CHECK_EQ(labels(), std::string("Update & restart, Cancel scheduled update"));
  CHECK_EQ(dom::trimmed(dom::textOf(uitest::find(ui, ".update-notice__open span"))), std::string("Updates on next launch"));

  // Restarting would lose what is not saved.
  click(ui, "#set-tray");
  press("Update & restart");
  ui.step(0.1);
  CHECK(dialog(ui));
  CHECK(pagetest::press(ui, "Cancel"));
  CHECK_EQ(labels(), std::string("Update & restart, Cancel scheduled update"));
  discard(ui);

  uitest::click(ui, ".update-notice__close");
  ui.step(0.05);
  CHECK(!visible(ui, ".update-notice"));
}

void testStorage(Runtime& ui)
{
  CHECK(visible(ui, "#clean-up"));
  // A new limit is only tried out until it is saved.
  retype(ui, "#set-limit", "500");
  ui.step(0.1);
  CHECK(!visible(ui, "#clean-up"));
  discard(ui);
  CHECK(visible(ui, "#clean-up"));
  click(ui, "#clean-up");
  ui.step(0.1);
  CHECK(dialog(ui));
  picture(ui, "clean-up");
  CHECK(press(ui, "Delete clips"));
  CHECK(uitest::waitFor(ui, [&] { return !visible(ui, "#clean-up"); }));

  click(ui, "#import-clips");
  ui.step(0.02);
  picture(ui, "import");
  CHECK(uitest::waitFor(ui, [&] { return visible(ui, "[data-shard-slot=\"import-result\"]"); }));
  picture(ui, "imported");
  CHECK(visible(ui, "[data-shard-component=\"hotkeys-elevated-notice\"]"));
}

} // namespace

int main(int argc, char** argv)
{
  if (argc > 1)
    g_pictures = argv[1];
  run("replay", 1600, 1000, [](Runtime& ui) {
    ui.router().go("settings");
    ui.step(0.1);
    testLayout(ui, 2);
    testSections(ui);
    testCost(ui);
    testDraft(ui);
    testValidation(ui);
    testLeaving(ui);
    testSearch(ui);
    testVideo(ui);
    testThemes(ui);
    testAudio(ui);
    testShortcuts(ui);
    testApp(ui);
    testUpdates(ui);
  });
  run("problems", 1100, 760, [](Runtime& ui) {
    ui.router().go("settings", {{"section", "storage"}});
    ui.step(0.1);
    CHECK_EQ(section(ui), std::string("storage"));
    testLayout(ui, 1);
    testStorage(ui);
  });
  run("problems", 480, 900, [](Runtime& ui) {
    ui.router().go("settings");
    ui.step(0.1);
    testLayout(ui, 1);
    testSections(ui);
  });
  run("idle", 3440, 1440, [](Runtime& ui) {
    ui.router().go("settings");
    ui.step(0.1);
    testLayout(ui, 2);
    testCentred(ui);
  });
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
