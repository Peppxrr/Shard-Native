// <shard-timeline> in an offscreen window: what it draws, what the pointer does
// to it and how long an hour-long recording takes to draw.
//
//   test_editor_element [folder [scale]]   also writes what it drew
#include "editor/timeline_element.h"
#include "runtime/runtime.h"
#include "test_util.h"

#include <RmlUi/Core/ElementDocument.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <utility>

using namespace shard;
using namespace shard::ui;
using namespace shard::ui::editor;

namespace {

constexpr int kWidth = 3440, kHeight = 400;

class TimelinePage final : public View {
public:
  std::string source() const override { return {}; }
  void mounted() override
  {
    Rml::ElementPtr element = root()->GetOwnerDocument()->CreateElement("shard-timeline");
    element->SetProperty("height", "300dp");
    timeline = static_cast<TimelineElement*>(root()->AppendChild(std::move(element)));
  }
  TimelineElement* timeline = nullptr;
};
TimelinePage* g_page = nullptr;

std::string g_pictures; // folder, or empty
void picture(Runtime& ui, const std::string& name)
{
  std::string error;
  if (!g_pictures.empty())
    CHECK(ui.screenshot(g_pictures + "/" + name + ".png", error));
}

std::vector<contract::AudioTrackInfo> audioTracks(int count = 2)
{
  std::vector<contract::AudioTrackInfo> tracks(static_cast<size_t>(count));
  for (int i = 0; i < count; ++i) {
    tracks[static_cast<size_t>(i)].streamIndex = i + 1;
    tracks[static_cast<size_t>(i)].audioIndex = i;
  }
  return tracks;
}

media::Image still(uint8_t shade)
{
  media::Image image;
  image.width = 16;
  image.height = 9;
  image.bgra.assign(16 * 9 * 4, shade);
  return image;
}

struct Pixel {
  int r = 0, g = 0, b = 0;
};
Pixel pixel(Runtime& ui, double x, double y)
{
  PixelImage image;
  if (!ui.readPixels(image))
    return {};
  const size_t at = (static_cast<size_t>(std::lround(y)) * static_cast<size_t>(image.width) + static_cast<size_t>(std::lround(x))) * 4;
  return {image.rgba[at], image.rgba[at + 1], image.rgba[at + 2]};
}
bool near(Pixel p, int r, int g, int b) { return std::abs(p.r - r) < 24 && std::abs(p.g - g) < 24 && std::abs(p.b - b) < 24; }

void testDrawing(Runtime& ui, TimelineElement& element)
{
  TimelineControl& control = element.control();
  CHECK(control.audioCollapsed());
  control.setAudioCollapsed(false);
  History history(splitLinkedClips(createState(60, audioTracks()), 20));
  control.onSelect = [&](const Selection& selection) {
    history.select(selection);
    control.setState(history.present());
  };
  int commits = 0;
  control.onCommit = [&](State next) {
    ++commits;
    history.commit(std::move(next));
    control.setState(history.present());
  };
  control.setState(history.present());
  control.setPlayhead(30);
  std::vector<float> game(6000), microphone(6000);
  for (size_t i = 0; i < game.size(); ++i) {
    game[i] = static_cast<float>(0.3 + 0.25 * std::sin(i * 0.05) * std::sin(i * 0.0071));
    microphone[i] = i % 900 < 500 ? static_cast<float>(0.2 + 0.2 * std::abs(std::sin(i * 0.31))) : 0.01f;
  }
  element.setPeaks({{1, std::make_shared<Peaks>(60, game)}, {2, std::make_shared<Peaks>(60, microphone)}});
  std::vector<contract::ClipLagSegment> lag(1);
  lag[0].start = 40;
  lag[0].end = 42;
  element.setDroppedFrames(lag);
  std::vector<double> wanted;
  element.onStillsWanted = [&](const std::vector<double>& times) { wanted = times; };
  ui.step(0.02);
  CHECK_EQ(control.width(), static_cast<double>(element.GetBox().GetSize().x));
  CHECK(!wanted.empty());
  for (int frame = 0; frame < 3 && !wanted.empty(); ++frame) {
    for (const double time : std::exchange(wanted, {}))
      element.addStill(time, still(static_cast<uint8_t>(40 + std::fmod(time * 7, 160))));
    ui.step(0.02);
  }
  CHECK(wanted.empty());

  const Rml::Vector2f origin = element.GetAbsoluteOffset(Rml::BoxArea::Border);
  const auto laneMiddle = [&](size_t lane) {
    const Lane& l = control.lanes()[lane];
    return origin.y + control.metrics().ruler + l.top + l.height / 2;
  };
  // Waveforms in the colours of their tracks; the playhead on top.
  CHECK(near(pixel(ui, origin.x + control.xOf(10), laneMiddle(1)), 0xd9, 0xa4, 0x41));
  CHECK(near(pixel(ui, origin.x + control.xOf(1), laneMiddle(2)), 0xd1, 0x6d, 0x8f));
  CHECK(near(pixel(ui, origin.x + control.xOf(30), laneMiddle(1)), 0xec, 0xed, 0xee));
  picture(ui, "drawing");

  // A drag through RmlUi moves the clip after the split by four seconds.
  const double y = laneMiddle(0), from = origin.x + control.xOf(40);
  ui.context().ProcessMouseMove(static_cast<int>(from), static_cast<int>(y), 0);
  ui.context().ProcessMouseButtonDown(0, 0);
  for (int i = 1; i <= 4; ++i) {
    ui.context().ProcessMouseMove(static_cast<int>(from + i * control.pxPerSecond()), static_cast<int>(y), 0);
    ui.step(0.02);
  }
  CHECK(control.moving());
  ui.context().ProcessMouseButtonUp(0, 0);
  ui.step(0.02);
  CHECK_EQ(commits, 1);
  CHECK(std::abs(history.present().video[1].timelineStart - 24) < 0.1);

  // Ctrl and the wheel zoom around the pointer.
  ui.context().ProcessMouseWheel(Rml::Vector2f(0, -3), Rml::Input::KM_CTRL);
  ui.step(0.02);

  CHECK(control.zoom() > 2);
}

// A timeline with every part on it: three video clips of 20 seconds without the
// middle one, and audio tracks that are normal, muted, left out and normal.
State everyPart()
{
  State state = splitLinkedClips(splitLinkedClips(createState(60, audioTracks(4)), 20), 40);
  state = separateAudio(state);
  state = deleteClip(state, kVideo, state.video[1].id);
  state = updateAudioTrack(state, 2, {.muted = true});
  return updateAudioTrack(state, 3, {.included = false});
}

void testParts(Runtime& ui, TimelineElement& element)
{
  element.SetProperty("height", "360dp");
  TimelineControl& control = element.control();
  control.onSelect = {};
  control.onCommit = {};
  control.zoomTo(1);
  control.setPlayhead(55);
  control.setSnapping(true);
  PeakMap peaks;
  for (int track = 1; track <= 4; ++track)
    peaks[track] = std::make_shared<Peaks>(60, std::vector<float>(6000, 0.5f));
  element.setPeaks(peaks);
  std::vector<contract::ClipLagSegment> lag(3);
  const char* causes[] = {"gpu_starved", "render_stall", "encoder_overloaded"};
  for (size_t i = 0; i < lag.size(); ++i)
    lag[i] = {.start = 42.0 + 4 * static_cast<double>(i), .end = 43.0 + 4 * static_cast<double>(i), .cause = causes[i]};
  element.setDroppedFrames(lag);
  element.onStillsWanted = {};
  element.clearStills();
  element.addStill(0, still(120));

  State linked = splitLinkedClips(splitLinkedClips(createState(60, audioTracks(4)), 20), 40);
  linked.selection = Selection{kVideo, linked.video[1].id};
  control.setState(linked);
  ui.step(0.02);
  picture(ui, "linked");

  State state = everyPart();
  state.selection = Selection{kVideo, state.video[0].id};
  control.setState(state);
  ui.step(0.02);
  picture(ui, "separate");
  state.selection = Selection{1, trackClips(state, 1)[0].id};
  control.setState(state);
  ui.step(0.02);
  picture(ui, "audio-selected");

  control.setAudioCollapsed(true);
  ui.step(0.02);
  picture(ui, "collapsed");
  control.setState(linked);
  ui.step(0.02);
  picture(ui, "collapsed-linked");
  control.setState(state);
  control.setAudioCollapsed(false);

  // The last video clip is dragged to the end of the first one.
  const double y = control.metrics().ruler + control.lanes()[0].height / 2;
  control.press({control.xOf(45), y});
  control.move({control.xOf(35), y});
  control.move({control.xOf(25.02), y});
  CHECK(control.guide().has_value());
  ui.step(0.02);
  picture(ui, "snapped");
  control.cancel();
}

// Rules of a theme on the hooks of the Theme API change what is drawn.
void testHooks(Runtime& ui, TimelineElement& element)
{
  TimelineControl& control = element.control();
  const TimelineMetrics& sizes = control.metrics();
  element.clearStills();
  int built = 0; // without stills, every time the timeline is built it asks for them
  element.onStillsWanted = [&](const std::vector<double>&) { ++built; };
  State state = everyPart();
  state.selection = Selection{kVideo, state.video[0].id};
  control.setState(state);
  ui.step(0.02);
  PixelImage before, after;
  CHECK(ui.readPixels(before));

  const auto theme = [&](const char* rules) {
    ui.setTheme({.name = "test", .rcss = rules});
    ui.step(0.02);
  };
  // A pixel of a lane. `y` is in dp and counts from the top of its clips, or
  // from the bottom when it is negative.
  const Rml::Vector2f origin = element.GetAbsoluteOffset(Rml::BoxArea::Border);
  const auto at = [&](size_t lane, double time, double y) {
    const Lane& l = control.lanes()[lane];
    const double top = origin.y + sizes.ruler + l.top + sizes.inset, height = l.height - 2 * sizes.inset;
    return pixel(ui, origin.x + std::round(control.xOf(time)), top + sizes.scale * y + (y < 0 ? height : 0));
  };
  // The same counted from the lower end of the lane, which is below its clips.
  const auto below = [&](size_t lane, double time, double y) {
    return at(lane, time, (control.lanes()[lane].height - sizes.inset) / sizes.scale - y);
  };
  const double middle = 25;

  // The first rule is one of the sample theme.
  theme(R"(
    body { --accent-2: #ff00ff; --timeline-selection: #00ff00; }
    [data-shard-page="editor"] [data-shard-component="timeline-segment"][data-selected="true"] { border-color: var(--accent-2); }
    [data-shard-component="timeline-segment"] { background-color: #204060; }
    [data-shard-component="timeline-segment"][data-selected="false"] { border: 4dp #ff8000; border-radius: var(--r-md); }
  )");
  picture(ui, "theme-video");
  CHECK(near(at(0, 10, 1), 0xff, 0, 0xff));
  CHECK(near(at(0, 10, middle), 0x20, 0x40, 0x60));
  CHECK(near(at(0, 50, 3), 0xff, 0x80, 0));
  CHECK(near(at(0, 50, 5), 0x20, 0x40, 0x60));
  CHECK(!near(at(0, 40, 0), 0xff, 0x80, 0)); // the corner is round
  CHECK(near(at(1, 10, 0), 0x07, 0xb9, 0x07)); // the audio of the selected clip

  theme(R"(
    body { --guide: #ffff00; }
    [data-shard-component="audio-clip"] { background-color: #204060; color: #00ffff; }
    [data-shard-component="audio-clip"][data-linked-selected="true"] { border: 2dp #ff0000; }
    [data-shard-component="audio-track"][data-muted="true"] { background-color: #400000; border-bottom: 2dp var(--guide); }
    [data-shard-component="audio-track"][data-included="false"] { opacity: 0; }
  )");
  CHECK(near(at(1, 30, 1.5), 0x20, 0x40, 0x60));
  CHECK(near(at(1, 30, middle), 0, 0xff, 0xff));
  CHECK(near(at(1, 10, 0), 0xb8, 0x07, 0x07)); // drawn at 70 %
  CHECK(near(below(2, 30, 3), 0x40, 0, 0));
  CHECK(near(below(2, 30, 1), 0xff, 0xff, 0));
  CHECK(!near(at(2, 30, middle), 0, 0xff, 0xff)); // the Default theme greys out what is muted
  CHECK(near(at(3, 30, middle), 0x17, 0x18, 0x1a));

  theme(R"(
    [data-shard-component="audio-track"] { --track-color: #00ff00; }
    [data-shard-slot="timeline-audio-only"] { background-color: #102080; border: 2dp #ff00ff; }
    [data-shard-slot="timeline-export-range"] { background-color: #ff0000; }
    [data-shard-slot="timeline-lag"][data-shard-state="gpu_starved"] { background-color: #ff0000; }
    [data-shard-slot="timeline-lag"][data-shard-state="render_stall"] { background-color: #00ff00; }
    [data-shard-slot="timeline-lag"][data-shard-state="encoder_overloaded"] { background-color: #0000ff; }
  )");
  picture(ui, "theme-slots");
  CHECK(near(at(1, 30, middle), 0, 0xff, 0));
  CHECK(near(at(4, 30, middle), 0, 0xff, 0));
  CHECK(near(at(0, 30, middle), 0x10, 0x20, 0x80));
  CHECK(near(at(0, 30, 0), 0xff, 0, 0xff));
  CHECK(near(pixel(ui, origin.x + control.xOf(30), origin.y + sizes.ruler - 2 * sizes.scale), 0xff, 0, 0));
  CHECK(near(at(0, 42.5, -3), 0xff, 0, 0));
  CHECK(near(at(0, 46.5, -3), 0, 0xff, 0));
  CHECK(near(at(0, 50.5, -3), 0, 0, 0xff));

  // Only a change of the style or the edit builds the timeline again.
  built = 0;
  for (int i = 0; i < 5; ++i) {
    control.setPlayhead(50 + i);
    ui.step(0.02);
  }
  CHECK_EQ(built, 0);
  theme("[data-shard-component=\"audio-track\"][data-selected=\"true\"] { background-color: #204060; }");
  CHECK_EQ(built, 1);
  CHECK(!near(below(1, 30, 3), 0x20, 0x40, 0x60));
  state.selection = Selection{1, trackClips(state, 1)[0].id};
  control.setState(state);
  ui.step(0.02);
  CHECK(near(below(1, 30, 3), 0x20, 0x40, 0x60));

  control.setAudioCollapsed(true);
  theme("[data-shard-slot=\"timeline-audio-mix\"] { background-color: #204060; color: #00ffff; }");
  const double band = 0.4 * (control.lanes()[0].height - 2 * sizes.inset) / sizes.scale;
  CHECK(near(at(0, 10, 1 - band), 0x20, 0x40, 0x60));
  CHECK(near(at(0, 10, -band / 2), 0, 0xff, 0xff));
  CHECK(!near(at(0, 10, -3 - band), 0x20, 0x40, 0x60));
  control.setAudioCollapsed(false);

  theme("[data-shard-slot=\"timeline-snap-guide\"] { border: 3dp var(--danger); }");
  const double y = sizes.ruler + control.lanes()[0].height / 2;
  control.press({control.xOf(45), y});
  control.move({control.xOf(35), y});
  control.move({control.xOf(25.02), y});
  ui.step(0.02);
  CHECK(control.guide().has_value());
  CHECK(near(at(1, control.guide().value_or(0), middle), 0xe5, 0x55, 0x5a));
  control.cancel();

  // Without the theme it looks as before.
  ui.setTheme({});
  state.selection = Selection{kVideo, state.video[0].id};
  control.setState(state);
  control.setPlayhead(55);
  ui.step(0.02);
  CHECK(ui.readPixels(after));
  CHECK(before.rgba == after.rgba);
}

// An hour with four hundred cuts. Only the visible part is drawn, so a new
// picture after scrolling must stay well inside a frame.
void testLongRecording(Runtime& ui, TimelineElement& element)
{
  element.SetProperty("height", "300dp");
  TimelineControl& control = element.control();
  State state = createState(3600, audioTracks());
  for (int i = 1; i < 400; ++i)
    state = splitLinkedClips(state, i * 9.0);
  control.setState(state);
  element.setPeaks({{1, std::make_shared<Peaks>(3600, std::vector<float>(180000, 0.5f))},
                    {2, std::make_shared<Peaks>(3600, std::vector<float>(180000, 0.25f))}});
  int asked = 0;
  element.onStillsWanted = [&](const std::vector<double>& times) {
    ++asked;
    for (const double time : times)
      element.addStill(time, still(90));
  };
  constexpr int kFrames = 20;
  const auto frames = [&](bool scroll) {
    // The fastest one: on a busy machine the others say how busy it is.
    double fastest = 1e9;
    for (int i = 0; i < kFrames; ++i) {
      const auto start = std::chrono::steady_clock::now();
      if (scroll)
        control.scrollTo(control.scrollX() + 37, 0);
      control.setPlayhead(control.playhead() + 0.5);
      ui.step(1 / 60.0);
      fastest = std::min(fastest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    return fastest;
  };
  for (const double zoom : {4.0, 40.0}) {
    control.zoomTo(zoom);
    ui.step(0.02);
    ui.step(0.02);
    // Scrolling builds the timeline again for every frame, playing only moves
    // the playhead. Both include the software rasteriser.
    const double scrolling = frames(true), playing = frames(false);
    std::printf("hour-long timeline at zoom %.0f: %.2f ms a frame while scrolling, %.2f ms while playing\n", zoom,
                scrolling, playing);
    CHECK(scrolling < 50);
    CHECK(asked < 40);
  }
}

} // namespace

int main(int argc, char** argv)
{
  RuntimeOptions options;
  options.assets = SHARD_TEST_ASSETS;
  options.offscreen = options.software = true;
  if (argc > 1)
    g_pictures = argv[1];
  if (argc > 2)
    options.scale = static_cast<float>(std::atof(argv[2]));
  options.width = kWidth;
  options.height = static_cast<int>(kHeight * options.scale);
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return 1;
  TimelineElement::registerTag();
  for (const char* sheet : {"rcss/tokens.rcss", "rcss/base.rcss", "rcss/shell.rcss", "rcss/editor.rcss"})
    ui->addStyle(sheet);
  CHECK(ui->loadShell("rml/gallery-shell.rml"));
  ui->router().add("editor", [] {
    auto page = std::make_unique<TimelinePage>();
    g_page = page.get();
    return page;
  });
  ui->router().go("editor");
  ui->step(0.02);
  CHECK(g_page && g_page->timeline);
  if (g_page && g_page->timeline) {
    testDrawing(*ui, *g_page->timeline);
    testParts(*ui, *g_page->timeline);
    testHooks(*ui, *g_page->timeline);
    testLongRecording(*ui, *g_page->timeline);
  }
  CHECK_EQ(ui->problems(), 0);
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
