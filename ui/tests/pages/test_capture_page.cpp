// The layout of the Capture page. Every page's style sheet is loaded at once, so
// this also notices when another page's rules reach this one.
#include "page_test.h"

#include "services/library_query.h"
#include "shard/util/duration.h"

#include <fstream>

using namespace shard;
using namespace shard::ui;
using namespace pagetest;

namespace {

Rml::ElementList all(Runtime& ui, const std::string& selector)
{
  Rml::ElementList found, shown;
  ui.document()->QuerySelectorAll(found, selector);
  for (Rml::Element* e : found)
    if (e->IsVisible(true))
      shown.push_back(e);
  return shown;
}

void testCards(Runtime& ui, float width)
{
  const auto page = dom::rectOf(uitest::find(ui, "#recent"));
  const auto thumbs = all(ui, "#recent .clip__thumb"), titles = all(ui, "#recent .clip__title");
  CHECK(thumbs.size() >= 4);
  CHECK_EQ(thumbs.size(), titles.size());
  for (size_t i = 0; i < thumbs.size() && i < titles.size(); ++i) {
    const auto thumb = dom::rectOf(thumbs[i]), title = dom::rectOf(titles[i]);
    CHECK(thumb.width > 120 && thumb.width < width / 2);
    CHECK(std::abs(thumb.width * 9 / 16 - thumb.height) < 2);
    CHECK(thumb.x >= page.x - 1 && thumb.x + thumb.width <= page.x + page.width + 1);
    CHECK(title.y >= thumb.y + thumb.height);
    if (i > 0) {
      const auto before = dom::rectOf(thumbs[i - 1]);
      CHECK(thumb.x >= before.x + before.width || thumb.y >= before.y + before.height);
    }
  }
}

void testShortcuts(Runtime& ui)
{
  const auto section = dom::rectOf(uitest::find(ui, ".capture-shortcuts"));
  const auto rows = all(ui, ".capture-shortcuts .fact");
  CHECK(rows.size() >= 4);
  for (Rml::Element* row : rows) {
    const auto name = dom::rectOf(row->QuerySelector(".fact__name"));
    CHECK(name.width > 60);
    float end = name.x + name.width;
    Rml::Element* keys = row->QuerySelector("shard-keys");
    for (int i = 0; keys && i < keys->GetNumChildren(); ++i) {
      Rml::Element* key = keys->GetChild(i);
      const auto box = dom::rectOf(key);
      CHECK(box.x >= end && box.width > 8);
      // What is written on it fits.
      CHECK(key->GetScrollWidth() <= key->GetClientWidth() + 1);
      end = box.x + box.width;
    }
    CHECK(end <= section.x + section.width + 1);
  }
}

// The mark for dropped frames is there when the clip has some, beside the length.
void testLagMark()
{
  App app("replay", 1600, 1000, "capture");
  Runtime& ui = app.ui();
  const auto marks = all(ui, "#recent .clip__lag");
  size_t expected = 0;
  const auto& clips = app::services().library().clips();
  for (size_t i = 0; i < all(ui, "#recent .clip__thumb").size(); ++i)
    expected += !services::clipLagText(clips[i]).empty();
  CHECK(expected > 0);
  CHECK_EQ(marks.size(), expected);
  for (Rml::Element* mark : marks) {
    CHECK(mark->GetAttribute<Rml::String>("title", "").find("dropped frames") != std::string::npos);
    const auto box = dom::rectOf(mark), length = dom::rectOf(mark->GetParentNode()->QuerySelector(".clip__duration"));
    CHECK(box.width > 10 && box.x + box.width <= length.x && std::abs(box.y - length.y) < 1);
  }
}

// The menu beside the sidebar's save button saves another length at once and
// leaves the chosen one as it is.
void testSaveMenu()
{
  App app("replay", 1280, 800, "library");
  Runtime& ui = app.ui();
  const size_t before = app::services().library().clips().size();
  const std::string label = shown(ui, "[data-shard-component=\"capture-button\"] .live__label");
  click(ui, "#save-length");
  picture(ui, "save-menu");
  CHECK(menuItem(ui, "Save last 5m") != nullptr);
  CHECK(choose(ui, "Save last 30s"));
  for (int i = 0; i < 200 && app::services().library().clips().size() == before; ++i)
    ui.step(0.05);
  CHECK_EQ(app::services().library().clips().size(), before + 1);
  CHECK(std::abs(app::services().library().clips().front().durationMs - 30000) < 1000);
  CHECK_EQ(shown(ui, "[data-shard-component=\"capture-button\"] .live__label"), label);
}

// A recording shows its clock and leaves the buttons as wide as they were.
void testSaveWhileRecording()
{
  App app("recording", 1280, 800, "library");
  Runtime& ui = app.ui();
  picture(ui, "sidebar-recording");
  const std::string save = "[data-shard-component=\"capture-button\"]";
  CHECK_EQ(shown(ui, save + " .live__label"), "Save " + util::formatDuration(app::recall("capture.clip-seconds", 60.0)));
  CHECK(shown(ui, ".live__state").starts_with("Recording "));
  const std::string record = ".live [data-shard-component=\"record-button\"]";
  const float width = dom::rectOf(uitest::find(ui, record)).width;
  uitest::click(ui, record);
  settle(ui);
  CHECK(shown(ui, ".live__state").ends_with(" ready to save"));
  CHECK_EQ(dom::rectOf(uitest::find(ui, record)).width, width);
}

// Every length fits on the button, also one with minutes and seconds. The
// tooltip has all of it.
void testSaveLabel()
{
  for (const char* scenario : {"replay", "recording"}) {
    App app(scenario, 1280, 800, "library");
    Runtime& ui = app.ui();
    const std::string save = "[data-shard-component=\"capture-button\"]";
    for (const double seconds : {190.0, 590.0, 3545.0, 60.0}) {
      app::remember("capture.clip-seconds", seconds);
      settle(ui);
      const std::string length = util::formatDuration(seconds);
      CHECK_EQ(shown(ui, save + " .live__label"), "Save " + length);
      CHECK_EQ(uitest::attribute(ui, save, "title"), "Save last " + length);
      const auto label = dom::rectOf(uitest::find(ui, save + " .live__label")), button = dom::rectOf(uitest::find(ui, save));
      CHECK(label.x >= button.x + 2 && label.right() <= button.right() - 2);
      if (seconds == 190)
        picture(ui, std::string("save-label-") + scenario);
    }
  }
}

// The length is taken hold of and dragged, also from far outside its edge.
void testDrag()
{
  App app("replay", 1600, 1000, "capture");
  Runtime& ui = app.ui();
  const double longest = app::services().capture().status().maxSeconds;
  const auto track = dom::rectOf(uitest::find(ui, "#buffer"));
  const auto chosen = [] { return app::recall("capture.clip-seconds", 60.0); };
  const auto at = [&](double seconds) {
    return Rml::Vector2f{track.right() - static_cast<float>(seconds / longest) * track.width, track.y + 30};
  };
  const auto button = [&](bool down) {
    const Runtime::Scope scope(ui);
    if (down)
      ui.context().ProcessMouseButtonDown(0, 0);
    else
      ui.context().ProcessMouseButtonUp(0, 0);
  };
  const auto drag = [&](Rml::Vector2f to) {
    uitest::moveTo(ui, to);
    ui.step(0.02);
  };
  const auto grip = dom::rectOf(uitest::find(ui, "#buffer .buffer__grip"));
  CHECK(grip.width > 3 && std::abs(grip.x + grip.width / 2 - at(chosen()).x) < 4);
  drag({grip.x + grip.width / 2, grip.y + grip.height / 2});
  button(true);
  std::vector<double> seen;
  for (const double seconds : {100.0, 150.0, 230.0}) {
    drag(at(seconds));
    seen.push_back(chosen());
    CHECK(std::abs(chosen() - seconds) <= 10);
  }
  CHECK(seen[0] < seen[1] && seen[1] < seen[2]);
  settle(ui);
  picture(ui, "dragged");
  CHECK(std::abs(dom::rectOf(uitest::find(ui, "#buffer .buffer__clip")).x - at(chosen()).x) < 3);
  // Beyond either end it stops there, whatever the mouse is over.
  drag({track.right() + 200, track.y + 300});
  CHECK_EQ(chosen(), 5.0);
  drag({1, track.y - 60});
  CHECK_EQ(chosen(), longest);
  drag(at(120));
  button(false);
  CHECK_EQ(chosen(), 120.0);
  drag(at(300));
  CHECK_EQ(chosen(), 120.0);
}

// The button that folds the sidebar is at its foot, away from the pages, in
// both forms. A window without room for the whole sidebar has none.
void testSidebarButton()
{
  {
    App narrow("replay", 900, 700, "library");
    CHECK(!visible(narrow.ui(), "#toggle-sidebar"));
  }
  App app("replay", 1280, 800, "library");
  Runtime& ui = app.ui();
  const auto state = [&] { return uitest::attribute(ui, "#app", "data-sidebar"); };
  const auto inPlace = [&] {
    const auto button = dom::rectOf(uitest::find(ui, "#toggle-sidebar")), side = dom::rectOf(uitest::find(ui, ".sidebar"));
    const auto last = dom::rectOf(uitest::find(ui, "[data-shard-nav=\"settings\"]"));
    return button.x >= side.x && button.right() <= side.right() && button.bottom() > side.bottom() - 60 && button.y > last.bottom() + 100;
  };
  CHECK_EQ(state(), std::string("full"));
  CHECK_EQ(uitest::count(ui, ".nav button"), 4);
  CHECK(inPlace());
  CHECK_EQ(uitest::attribute(ui, "#toggle-sidebar", "title"), std::string("Collapse sidebar"));
  click(ui, "#toggle-sidebar");
  CHECK_EQ(state(), std::string("rail"));
  picture(ui, "rail");
  CHECK_EQ(uitest::count(ui, ".nav button"), 4);
  CHECK(inPlace());
  CHECK_EQ(uitest::attribute(ui, "#toggle-sidebar", "title"), std::string("Expand sidebar"));
  // The way to the Capture page leaves it folded.
  click(ui, "[data-shard-nav=\"capture\"]");
  CHECK_EQ(state(), std::string("rail"));
  CHECK_EQ(ui.document()->GetAttribute<Rml::String>("data-page", ""), std::string("capture"));
  click(ui, "#toggle-sidebar");
  CHECK_EQ(state(), std::string("full"));
}

// At the smallest window size every control stays inside the page.
void testNarrow()
{
  App app("recording", 480, 360, "capture");
  Runtime& ui = app.ui();
  picture(ui, "narrow");
  const auto track = dom::rectOf(uitest::find(ui, "#buffer"));
  for (const char* what : {".session__actions shard-segmented", ".session__save", "[data-shard-page=\"capture\"] [data-shard-component=\"record-button\"]"}) {
    const auto box = dom::rectOf(uitest::find(ui, what));
    CHECK(box.width > 0 && box.x >= track.x - 1 && box.right() <= track.right() + 1);
  }
  // The lengths stand side by side, none on top of the next.
  Rml::ElementList lengths;
  ui.document()->QuerySelectorAll(lengths, ".session__actions .segment");
  CHECK_EQ(lengths.size(), size_t(4));
  for (size_t i = 1; i < lengths.size(); ++i)
    CHECK(dom::rectOf(lengths[i]).x >= dom::rectOf(lengths[i - 1]).right() - 1);
}

// At a scale of 1.25 in a window of 2048 x 1152 pixels, three rows of clips
// reached into the padding at the end of the page. The scroll bar came and went
// with every frame, and the clips grew and shrank with it.
void testSettles()
{
  App app("recording", 2048, 1152, "capture", 1.25f);
  Runtime& ui = app.ui();
  Rml::Element* recent = uitest::find(ui, "#recent");
  const float width = recent->GetClientWidth();
  for (int frame = 0; frame < 6; ++frame) {
    ui.step(0.02);
    CHECK_EQ(recent->GetClientWidth(), width);
  }
}

// What the core and the services report reaches the user, once.
void testMessages()
{
  App app("problems", 1600, 1000, "capture");
  const std::string cause = uitest::find(app.ui(), "[data-shard-component=\"perf-hint\"]")->GetAttribute<Rml::String>("data-shard-state", "");
  CHECK(cause == "gpu_starved" || cause == "render_stall" || cause == "encoder_overloaded");
  Runtime& ui = app.ui();
  CHECK_EQ(all(ui, ".toast").size(), size_t(1));
  CHECK(shown(ui, ".toast--error .toast__text").find("drive is too slow") != std::string::npos);
  CHECK_EQ(shown(ui, ".toast__detail"), std::string("recording_now.mp4"));
  picture(ui, "capture-problems");
  const services::Toast again{services::ToastKind::Error, shown(ui, ".toast--error .toast__text span"), "another.mp4"};
  app::services().system().toast.emit(again);
  settle(ui);
  CHECK_EQ(all(ui, ".toast").size(), size_t(1));
  CHECK_EQ(shown(ui, ".toast__detail"), std::string("another.mp4"));
  app::services().system().toast.emit({services::ToastKind::Info, "Recording saved to library", ""});
  settle(ui);
  CHECK_EQ(all(ui, ".toast").size(), size_t(2));
  // An error stays, the rest goes by itself.
  for (int i = 0; i < 50; ++i)
    ui.step(0.1);
  CHECK_EQ(all(ui, ".toast").size(), size_t(1));
  CHECK(visible(ui, ".toast--error"));
}

// A paused cleanup says so here, not only in Settings.
void testCleanUp()
{
  App app("problems", 1600, 1000, "capture");
  Runtime& ui = app.ui();
  CHECK_EQ(app::services().storage().status().reason, std::string("needs-review"));
  CHECK(shown(ui, ".storage-note p").find("Cleanup is paused") == 0);
  const size_t before = app::services().library().clips().size();
  const auto reclaim = static_cast<size_t>(app::services().storage().status().reclaimCount);
  CHECK(reclaim > 0);
  click(ui, "#clean-up");
  CHECK(visible(ui, ".modal"));
  CHECK_EQ(app::services().library().clips().size(), before);
  click(ui, ".modal .btn--danger");
  CHECK(uitest::waitFor(ui, [&] { return app::services().library().clips().size() == before - reclaim; }));
  settle(ui);
  CHECK(!visible(ui, ".storage-note #clean-up"));
}

// An export is in the sidebar of every page.
void testExport()
{
  App app("replay", 1280, 800, "library");
  Runtime& ui = app.ui();
  CHECK(!visible(ui, ".export-line"));
  ui.router().go("library", {{"clip", app::services().library().clips().front().id}});
  settle(ui);
  click(ui, "#viewer-export");
  ui.router().go("games");
  settle(ui);
  CHECK(visible(ui, ".export-line"));
  CHECK(!shown(ui, ".export-line .sidebar__text").empty());
  picture(ui, "export-line");
  click(ui, ".export-line__cancel");
  CHECK(uitest::waitFor(ui, [&] { return !visible(ui, ".export-line"); }));
}

// What the app takes from the data folder before it opens the window.
void testStart()
{
  for (const bool accelerated : {true, false}) {
    shardtest::TempDir data("start");
    std::ofstream(data.path / "settings.json") << "{\"app\":{\"hardwareAcceleration\":" << (accelerated ? "true" : "false") << "}}";
    RuntimeOptions options;
    options.userData = data.path.string();
    CHECK(claimInstance(options, {}));
    CHECK_EQ(options.software, !accelerated);
    CHECK_EQ(options.userData, data.path.string());
    releaseApp();
  }
}

void run()
{
  testStart();
  testLagMark();
  testSaveMenu();
  testSaveWhileRecording();
  testSaveLabel();
  testDrag();
  testSidebarButton();
  testNarrow();
  testSettles();
  testMessages();
  testCleanUp();
  testExport();
  for (const auto& [width, height] : {std::pair{640, 440}, {800, 1000}, {960, 700}, {1100, 760}, {1600, 1000}, {3440, 1440}}) {
    App app("replay", width, height, "capture");
    testCards(app.ui(), static_cast<float>(width));
    testShortcuts(app.ui());
    picture(app.ui(), "capture-" + std::to_string(width));
  }
}

} // namespace

int main(int argc, char** argv) { return finish(argc, argv, run); }
