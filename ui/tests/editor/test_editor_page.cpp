// The editor page in the real app shell with the sample library, without a
// window: everything goes through the mouse and the keyboard.
//
//   test_editor_page [folder]   also writes pictures of what it opened
#include "../ui_test_util.h"

#include "app/app.h"
#include "editor/clip_export.h"
#include "editor/export_result.h"
#include "editor/timeline_element.h"
#include "render/image_decode.h"
#include "runtime/app_entry.h"
#include "services/fake_services.h"
#include "services/text.h"
#include "widgets/widgets.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace shard;
using namespace shard::ui;
using namespace shard::ui::editor;
using namespace Rml::Input;

namespace {

std::string g_pictures;

void picture(Runtime& ui, const std::string& name)
{
  PixelImage image;
  if (!g_pictures.empty())
    CHECK(ui.readPixels(image) && encodePng(g_pictures + "/" + name + ".png", image));
}

services::LibraryService& library() { return app::services().library(); }

const contract::ClipRecord* clipById(const std::string& id)
{
  for (const contract::ClipRecord& clip : library().clips())
    if (clip.id == id)
      return &clip;
  return nullptr;
}

TimelineElement& timeline(Runtime& ui) { return *dynamic_cast<TimelineElement*>(uitest::find(ui, "#timeline")); }
const State& edit(Runtime& ui) { return timeline(ui).control().state(); }

bool disabled(Runtime& ui, const std::string& selector)
{
  const Rml::Element* e = uitest::find(ui, selector);
  return !e || e->HasAttribute("disabled");
}
bool visible(Runtime& ui, const std::string& selector)
{
  const Rml::Element* e = uitest::find(ui, selector);
  return e && e->IsVisible(true);
}
// The library stays loaded behind the editor and has an export button too.
std::string button(const char* action) { return std::string("#editor [data-event-click=\"") + action + "\"]"; }

// On the page, in window pixels.
Rml::Vector2f at(Runtime& ui, double seconds, int lane)
{
  const TimelineControl& control = timeline(ui).control();
  const Lane& row = control.lanes()[static_cast<size_t>(lane)];
  return timeline(ui).GetAbsoluteOffset(Rml::BoxArea::Content) +
         Rml::Vector2f(static_cast<float>(control.xOf(seconds)), static_cast<float>(control.metrics().ruler + row.top + row.height / 2));
}

// Types into a field that already has the focus, over what it holds.
void retype(Runtime& ui, const std::string& text)
{
  uitest::key(ui, KI_A, KM_CTRL);
  uitest::type(ui, text);
  uitest::key(ui, KI_RETURN);
}

void openClip(Runtime& ui, const std::string& id)
{
  ui.router().go("editor", {{"clip", id}});
  CHECK(uitest::waitFor(ui, [&] { return uitest::find(ui, "#timeline") && !disabled(ui, button("export")); }));
}

void testEditing(Runtime& ui, double length)
{
  CHECK_EQ(edit(ui).video.size(), size_t(1));
  CHECK_EQ(edit(ui).audio.size(), size_t(3));
  CHECK(disabled(ui, button("undo")) && disabled(ui, button("reset")));

  // Five seconds on, then split there.
  uitest::key(ui, KI_RIGHT);
  uitest::key(ui, KI_S);
  CHECK_EQ(edit(ui).video.size(), size_t(2));
  CHECK(!disabled(ui, button("undo")) && !disabled(ui, button("reset")));

  // The right half is selected; deleting it leaves the first five seconds.
  uitest::key(ui, KI_DELETE);
  CHECK_EQ(edit(ui).video.size(), size_t(1));
  CHECK(std::abs(exportRange(edit(ui)).duration() - 5) < 0.01);

  uitest::key(ui, KI_Z, KM_CTRL);
  uitest::key(ui, KI_Z, KM_CTRL);
  CHECK_EQ(edit(ui).video.size(), size_t(1));
  CHECK(std::abs(exportRange(edit(ui)).duration() - length) < 0.01);
  uitest::key(ui, KI_Y, KM_CTRL);
  CHECK_EQ(edit(ui).video.size(), size_t(2));
  uitest::click(ui, button("reset"));
  CHECK_EQ(edit(ui).video.size(), size_t(1));
  CHECK(disabled(ui, button("reset")));
}

void testInspector(Runtime& ui)
{
  uitest::clickAt(ui, at(ui, 3, 0));
  CHECK(visible(ui, "#sel-start"));

  // A time that makes no sense stays in the field and changes nothing.
  uitest::click(ui, "#sel-start input");
  retype(ui, "soon");
  CHECK_EQ(uitest::attribute(ui, "#sel-start", "data-shard-state"), std::string("invalid"));
  CHECK(std::abs(edit(ui).video.front().timelineStart) < 1e-6);
  retype(ui, "0:02.500");
  CHECK_EQ(uitest::attribute(ui, "#sel-start", "data-shard-state"), std::string());
  CHECK(std::abs(edit(ui).video.front().timelineStart - 2.5) < 0.001);
  uitest::click(ui, "#editor .editor-name"); // out of the field
  uitest::key(ui, KI_Z, KM_CTRL);
  CHECK(std::abs(edit(ui).video.front().timelineStart) < 1e-6);

  // One drag of a volume slider is one step back.
  const std::string slider = ".editor-track shard-slider";
  Rml::Element* track = uitest::reveal(ui, slider);
  const Rml::Vector2f middle = uitest::centre(track);
  uitest::moveTo(ui, middle);
  ui.context().ProcessMouseButtonDown(0, 0);
  for (int i = 1; i <= 10; ++i) {
    uitest::moveTo(ui, middle + Rml::Vector2f(static_cast<float>(i * 4), 0));
    ui.step(0.02);
  }
  ui.context().ProcessMouseButtonUp(0, 0);
  ui.step(0.02);
  CHECK(edit(ui).audio.front().volume > 1.1);
  uitest::key(ui, KI_Z, KM_CTRL);
  CHECK_EQ(edit(ui).audio.front().volume, 1.0);

  uitest::click(ui, ".editor-track shard-switch");
  CHECK(!edit(ui).audio.front().included);
  uitest::key(ui, KI_Z, KM_CTRL);
  CHECK(edit(ui).audio.front().included);
  CHECK_EQ(uitest::count(ui, ".editor-track shard-switch[checked]"), 3);
}

// Folded into the video clips at first, with a row for each track on demand.
void testAudioRows(Runtime& ui)
{
  const TimelineControl& control = timeline(ui).control();
  const auto view = [&] { return uitest::attribute(ui, "#timeline-pane", "data-audio-view"); };
  const auto height = [&] { return uitest::find(ui, "#timeline-pane")->GetBox().GetSize(Rml::BoxArea::Border).y; };
  const std::string toggle = ".editor-label[data-track=\"-1\"] .icon-btn";
  ui.step(0.02);
  CHECK_EQ(view(), std::string("collapsed"));
  CHECK_EQ(control.lanes().size(), size_t(1));
  CHECK_EQ(uitest::count(ui, ".editor-label"), 1);
  CHECK_EQ(dom::textOf(uitest::find(ui, ".editor-label__more")), std::string("3 audio tracks"));
  const float low = height();
  picture(ui, "audio-collapsed");

  // Separated tracks get their rows. What is selected there goes with them.
  uitest::click(ui, button("link"));
  ui.step(0.02);
  CHECK_EQ(view(), std::string("expanded"));
  CHECK_EQ(control.lanes().size(), size_t(4));
  CHECK(height() > low + 60);
  uitest::clickAt(ui, at(ui, 3, 1));
  CHECK(edit(ui).selection && edit(ui).selection->track != kVideo);
  uitest::click(ui, toggle);
  ui.step(0.02);
  CHECK_EQ(view(), std::string("collapsed"));
  CHECK(!edit(ui).selection);
  CHECK(!edit(ui).audioLinked);
  picture(ui, "audio-collapsed-separate");
  uitest::key(ui, KI_Z, KM_CTRL);
  CHECK(edit(ui).audioLinked);

  uitest::click(ui, toggle);
  ui.step(0.02);
  CHECK_EQ(view(), std::string("expanded"));
  CHECK_EQ(uitest::count(ui, ".editor-label"), 4);
  CHECK_EQ(dom::textOf(uitest::find(ui, ".editor-label__more")), std::string());
  picture(ui, "audio-expanded");
}

void testMenus(Runtime& ui)
{
  uitest::key(ui, KI_HOME);
  uitest::key(ui, KI_RIGHT);
  uitest::clickAt(ui, at(ui, 8, 0), 1);
  ui.step(0.02);
  CHECK(visible(ui, ".menu__item"));
  picture(ui, "menu");
  uitest::click(ui, ".menu__item"); // "Split linked clips"
  ui.step(0.02);
  CHECK_EQ(edit(ui).video.size(), size_t(2));
  CHECK_EQ(uitest::count(ui, ".menu__item"), 0);
  uitest::key(ui, KI_Z, KM_CTRL);

  testAudioRows(ui);

  // Keys go to an open menu and not to the page behind it.
  uitest::click(ui, ".editor-label[data-track=\"2\"]", 1);
  ui.step(0.02);
  CHECK(visible(ui, ".menu__item"));
  uitest::key(ui, KI_S);
  CHECK_EQ(edit(ui).video.size(), size_t(1));
  uitest::key(ui, KI_ESCAPE);
  ui.step(0.02);
  CHECK_EQ(uitest::count(ui, ".menu__item"), 0);

  // What themes can see of the audio.
  const auto audio = [&](const char* name) {
    return uitest::find(ui, "#timeline-pane")->GetAttribute<Rml::String>(name, "");
  };
  CHECK_EQ(audio("data-audio"), Rml::String("linked"));
  CHECK_EQ(audio("data-audio-view"), Rml::String("expanded"));
  uitest::click(ui, button("link"));
  ui.step(0.02);
  CHECK_EQ(audio("data-audio"), Rml::String("separate"));
  uitest::key(ui, KI_Z, KM_CTRL);
  ui.step(0.02);
  CHECK_EQ(audio("data-audio"), Rml::String("linked"));
}

// The divider above the timeline. Themes see its height as --editor-timeline-h.
void testTimelineHeight(Runtime& ui)
{
  Rml::Element* body = uitest::find(ui, "#editor-body");
  Rml::Element* inspector = uitest::find(ui, "#inspector");
  const auto height = [&] {
    const Rml::Property* value = body->GetLocalProperty("--editor-timeline-h");
    return value ? value->Get<Rml::String>() : std::string();
  };
  const auto shown = [&] { return std::lround(uitest::find(ui, "#timeline-pane")->GetBox().GetSize(Rml::BoxArea::Border).y); };
  const auto followed = [&] { return inspector->GetProperty(Rml::PropertyId::MinHeight)->GetNumericValue().number; };
  ui.setTheme({.name = "test", .rcss = "#inspector { min-height: var(--editor-timeline-h, 1dp); }"});
  ui.step(0.02);
  CHECK_EQ(uitest::attribute(ui, "#editor-body", "data-timeline-size"), std::string("auto"));
  CHECK_EQ(height(), std::string());
  CHECK_EQ(followed(), 1.f);

  const long natural = shown();
  const auto divider = [&] { return uitest::centre(uitest::find(ui, "#timeline-split")); };
  const auto drag = [&](float to) {
    const Rml::Vector2f from = divider();
    uitest::moveTo(ui, from);
    ui.context().ProcessMouseButtonDown(0, 0);
    uitest::moveTo(ui, {from.x, from.y - 10});
    uitest::moveTo(ui, {from.x, to});
    ui.context().ProcessMouseButtonUp(0, 0);
    ui.step(0.02);
  };
  const auto reset = [&] {
    uitest::clickAt(ui, divider());
    uitest::clickAt(ui, divider());
    CHECK_EQ(uitest::attribute(ui, "#editor-body", "data-timeline-size"), std::string("auto"));
    CHECK_EQ(shown(), natural);
    CHECK_EQ(height(), std::string());
    CHECK_EQ(followed(), 1.f);
  };
  // The second goes no higher than there is room for, and the last to the
  // height it has anyway.
  const float bottom = body->GetAbsoluteTop() + body->GetClientHeight();
  for (const float wanted : {static_cast<float>(natural) + 40, bottom, static_cast<float>(natural)}) {
    drag(bottom - wanted);
    CHECK_EQ(uitest::attribute(ui, "#editor-body", "data-timeline-size"), std::string("custom"));
    CHECK_EQ(height(), std::to_string(shown()) + "dp");
    CHECK_EQ(followed(), static_cast<float>(shown()));
    CHECK(wanted == bottom ? shown() > natural + 40 && shown() < std::lround(bottom) - 100 : shown() == std::lround(wanted));
    reset();
  }

  // With less room the rows scroll below the ruler and leave the tools alone.
  drag(bottom - 160);
  TimelineElement& element = timeline(ui);
  CHECK(element.control().largestScrollY() > 20);
  const auto upper = [&] { // the pane down to the end of the ruler
    PixelImage image;
    CHECK(ui.readPixels(image));
    const auto line = [&](float y) { return image.rgba.begin() + static_cast<std::ptrdiff_t>(std::lround(y)) * image.width * 4; };
    return std::vector(line(uitest::find(ui, "#timeline-pane")->GetAbsoluteTop()),
                       line(element.GetAbsoluteTop() + static_cast<float>(element.control().metrics().ruler) - 2));
  };
  const Rml::Vector2f clips = at(ui, 3, 0);
  uitest::moveTo(ui, clips);
  ui.step(0.02);
  const auto before = upper();
  {
    const Runtime::Scope scope(ui);
    ui.context().ProcessMouseWheel(Rml::Vector2f(0, 20), 0);
  }
  ui.step(0.02);
  ui.step(0.02);
  CHECK_EQ(element.control().scrollY(), element.control().largestScrollY());
  picture(ui, "scrolled-rows");
  CHECK(upper() == before);
  reset();
  ui.setTheme({});
  ui.step(0.02);
}

void testPlayback(Runtime& ui)
{
  uitest::key(ui, KI_HOME);
  uitest::key(ui, KI_SPACE);
  for (int i = 0; i < 25; ++i)
    ui.step(0.04);
  uitest::key(ui, KI_SPACE);
  const double stopped = timeline(ui).control().playhead();
  CHECK(stopped > 0.8 && stopped < 1.3);
  ui.step(0.2);
  CHECK_EQ(timeline(ui).control().playhead(), stopped);
}

void testRename(Runtime& ui, const std::string& id)
{
  const std::string before = clipById(id)->path;
  uitest::key(ui, KI_F2);
  ui.step(0.02);
  CHECK_EQ(uitest::focused(ui), std::string("input#rename"));
  uitest::key(ui, KI_ESCAPE);
  CHECK(!visible(ui, "#rename"));
  CHECK_EQ(clipById(id)->path, before);

  const Rml::Vector2f title = uitest::centre(uitest::find(ui, "#editor-title"));
  uitest::clickAt(ui, title);
  uitest::clickAt(ui, title);
  ui.step(0.02);
  CHECK_EQ(uitest::focused(ui), std::string("input#rename"));
  uitest::key(ui, KI_ESCAPE);

  uitest::key(ui, KI_F2);
  ui.step(0.02);
  retype(ui, "Triple on mid");
  CHECK(uitest::waitFor(ui, [&] { return uitest::text(ui, ".editor-name__text") == "Triple on mid"; }));
  CHECK(clipById(id)->path.find("Triple on mid.mp4") != std::string::npos);
}

void testDraft(Runtime& ui, const std::string& id, const std::string& other)
{
  uitest::key(ui, KI_HOME);
  uitest::key(ui, KI_RIGHT);
  uitest::key(ui, KI_S);
  CHECK_EQ(edit(ui).video.size(), size_t(2));
  openClip(ui, other);
  CHECK_EQ(edit(ui).video.size(), size_t(1));
  CHECK_EQ(timeline(ui).control().playhead(), 0.0);
  openClip(ui, id);
  CHECK_EQ(edit(ui).video.size(), size_t(2));
  uitest::click(ui, button("reset"));
}

void settle(Runtime& ui)
{
  for (int i = 0; i < 30; ++i)
    ui.step(0.02);
}

void testFailedExport(Runtime& ui)
{
  bool left = false;
  openExportResult(uitest::find(ui, "#editor"), {.ok = false, .error = "The disk is full."}, std::make_shared<VideoSurface>(),
                   {.open = [&](const std::string&) { left = true; }, .library = [&] { left = true; }});
  settle(ui);
  CHECK_EQ(uitest::count(ui, ".modal"), 1);
  CHECK(visible(ui, ".export-result .notice"));
  CHECK(!visible(ui, "#export-open"));
  picture(ui, "failed");
  uitest::key(ui, KI_RETURN);
  settle(ui);
  CHECK_EQ(uitest::count(ui, ".modal"), 0);
  CHECK(!left);
}

void testExport(Runtime& ui, const std::string& id)
{
  uitest::click(ui, button("export"));
  settle(ui);
  CHECK(visible(ui, button("cancel_export")));
  CHECK(uitest::text(ui, ".editor-progress__text").find("Encoding") == 0);
  picture(ui, "exporting");

  // Leaving or quitting would end the export, so both ask first.
  bool quit = false;
  CHECK(!ui.router().mayQuit([&] { quit = true; }));
  settle(ui);
  CHECK_EQ(uitest::count(ui, ".modal"), 1);
  uitest::key(ui, KI_ESCAPE);
  settle(ui);
  CHECK(!quit && uitest::count(ui, ".modal") == 0);
  uitest::click(ui, button("cancel_export"));
  CHECK(uitest::waitFor(ui, [&] { return visible(ui, button("export")); }));
  CHECK_EQ(uitest::count(ui, ".modal"), 0);

  uitest::click(ui, button("export"));
  CHECK(uitest::waitFor(ui, [&] { return uitest::find(ui, "#export-open") != nullptr; }));
  settle(ui);
  CHECK_EQ(uitest::count(ui, ".modal"), 1);
  CHECK_EQ(uitest::text(ui, ".export-result__name"), std::string("Triple on mid-edited.mp4"));
  CHECK(!disabled(ui, "#export-open"));
  picture(ui, "result");
  // The page behind a dialog hears no keys.
  uitest::key(ui, KI_S);
  CHECK_EQ(edit(ui).video.size(), size_t(1));
  uitest::key(ui, KI_ESCAPE);
  ui.step(0.02);
  CHECK_EQ(uitest::count(ui, ".modal"), 0);
  CHECK_EQ(ui.router().current(), std::string("editor"));

  uitest::click(ui, button("export"));
  CHECK(uitest::waitFor(ui, [&] { return uitest::find(ui, "#export-open") != nullptr; }));
  ui.step(0.02);
  uitest::key(ui, KI_RETURN);
  CHECK(uitest::waitFor(ui, [&] { return ui.router().current() == "library"; }));
  CHECK(clipById(id) != nullptr);

  // Leaving the editor does not end the export. The library shows it, nothing
  // else can be exported meanwhile, and a notice says when it is done.
  openClip(ui, id);
  size_t clips = library().clips().size();
  uitest::click(ui, button("export"));
  ui.router().go("library");
  settle(ui);
  CHECK_EQ(uitest::count(ui, ".modal"), 0);
  CHECK_EQ(ui.router().current(), std::string("library"));
  CHECK(visible(ui, ".export-line"));
  openClip(ui, id);
  uitest::click(ui, button("export"));
  settle(ui);
  CHECK(visible(ui, button("export"))); // not started
  CHECK(uitest::text(ui, ".toast__text span").find("Another export is running") == 0);
  // Quitting asks, also from another page.
  bool mayQuit = editor::keptExportMayQuit([&] { quit = true; });
  settle(ui);
  CHECK(!mayQuit && uitest::count(ui, ".modal") == 1);
  uitest::key(ui, KI_RETURN); // keeps exporting
  settle(ui);
  CHECK(!quit && visible(ui, ".export-line") == false); // the editor has no sidebar
  ui.router().go("library");
  CHECK(uitest::waitFor(ui, [&] { return library().clips().size() == clips + 1; }));
  settle(ui);
  CHECK(!visible(ui, ".export-line"));
  CHECK(editor::runningExport() == nullptr);

  // Cancelled in the sidebar: no result and no library entry.
  openClip(ui, id);
  clips = library().clips().size();
  uitest::click(ui, button("export"));
  ui.router().go("library");
  settle(ui);
  uitest::click(ui, ".export-line__cancel");
  CHECK(uitest::waitFor(ui, [&] { return editor::runningExport() == nullptr; }));
  settle(ui);
  CHECK(!visible(ui, ".export-line") && library().clips().size() == clips);
}

} // namespace

int main(int argc, char** argv)
{
  if (argc > 1)
    g_pictures = argv[1];
  RuntimeOptions options;
  options.assets = SHARD_TEST_ASSETS;
  options.offscreen = options.software = true;
  options.width = 1600;
  options.height = 1000;
  options.fixture = {{"scenario", "replay"}};
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return 1;
  registerWidgets(*ui);
  registerApp(*ui);

  // Two clips from the folder exports go to: that is where the sample library
  // keeps its edits.
  std::string clip, other;
  ui->step(0.02);
  for (const contract::ClipRecord& record : library().clips())
    if (record.source == "edited" && record.durationMs > 12000)
      (clip.empty() ? clip : other) = record.id;
  CHECK(!clip.empty() && !other.empty());
  if (!clip.empty() && !other.empty()) {
    openClip(*ui, clip);
    testEditing(*ui, clipById(clip)->durationMs / 1000);
    testInspector(*ui);
    testMenus(*ui);
    testPlayback(*ui);
    testTimelineHeight(*ui);
    testRename(*ui, clip);
    testDraft(*ui, clip, other);
    testFailedExport(*ui);
    testExport(*ui, clip);
  }
  CHECK_EQ(ui->problems(), 0);
  releaseApp();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
