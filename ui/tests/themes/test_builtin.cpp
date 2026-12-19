// The built-in themes: readable, complete, no page wider than the window, and
// pictures that show when a change moves or recolours something.
//
// After a wanted change, SHARD_UPDATE_GOLDENS=1 writes the pictures anew; look
// at them before they are committed.
#include "app_tests.h"

#include "app/app.h"
#include "editor/timeline_element.h"
#include "render/image_decode.h"
#include "services/image_file.h"
#include "themes/css/color.h"
#include "themes/theme_engine.h"
#include "widgets/overlays.h"

#include <RmlUi/Core/ElementDocument.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

using namespace shard::ui;
using namespace uitest;
namespace fs = std::filesystem;

namespace {

fs::path here() { return fs::path(SHARD_SOURCE_DIR) / "ui/tests/themes"; }

std::string readFile(const fs::path& path)
{
  std::ifstream in(path, std::ios::binary);
  std::stringstream out;
  out << in.rdbuf();
  return out.str();
}

std::string utf8(const fs::path& path)
{
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

// --- contrast ----------------------------------------------------------------

double luminance(const themes::css::Color& c)
{
  const auto linear = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
  return 0.2126 * linear(c.r) + 0.7152 * linear(c.g) + 0.0722 * linear(c.b);
}

void testReadable(const std::string& theme)
{
  const auto& variables = app::themes().variables();
  const auto contrast = [&](const char* text, const char* surface) {
    const auto a = themes::css::parseColor(variables.at(text)), b = themes::css::parseColor(variables.at(surface));
    CHECK(a && b);
    const double x = a ? luminance(*a) : 0, y = b ? luminance(*b) : 0;
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
  };
  const auto expect = [&](const char* text, const char* surface, double least) {
    const double found = contrast(text, surface);
    if (found < least)
      std::fprintf(stderr, "%s: %s on %s has a contrast of %.2f\n", theme.c_str(), text, surface, found);
    CHECK(found >= least);
  };
  for (const char* surface : {"--bg-0", "--bg-1", "--bg-2"}) {
    expect("--fg", surface, 7);
    expect("--fg-2", surface, 4.5);
    expect("--fg-3", surface, 4.5);
    expect("--accent-2", surface, 3);
    expect("--focus", surface, 3);
  }
  expect("--accent-ink", "--accent", 4.5);
}

// --- pages -------------------------------------------------------------------

void testWidth(Runtime& ui, const std::string& theme)
{
  const int width = ui.context().GetDimensions().x;
  for (const std::string page : {"capture", "library", "games", "settings", "editor", "gallery"}) {
    ui.router().go(page, page == "editor" ? Params{{"clip", "clip-1"}} : Params{});
    ui.step(0.02);
    ui.step(0.02);
    for (const char* selector : {"[data-shard-page]", "[data-shard-slot=\"content\"]", ".page-scroll"}) {
      Rml::ElementList elements;
      ui.document()->QuerySelectorAll(elements, selector);
      for (Rml::Element* e : elements) {
        const bool fits = !e->IsVisible(true) || e->GetScrollWidth() <= e->GetClientWidth() + 1;
        if (!fits)
          std::fprintf(stderr, "%s: %s on %s is %.0f wide, the window %d\n", theme.c_str(), selector, page.c_str(), e->GetScrollWidth(), width);
        CHECK(fits);
      }
    }
  }
}

// --- pictures ----------------------------------------------------------------

class Board final : public View {
public:
  std::string source() const override { return {}; }
  void mounted() override { root()->SetInnerRML(readFile(here() / "board.rml")); }
};

// Two timelines with everything a theme can change on them: one with a row for
// every audio track, and one with the mix of them, where a clip is dragged
// against another.
class Timelines final : public View {
public:
  std::string source() const override { return {}; }
  void mounted() override
  {
    using namespace editor;
    root()->SetAttribute("data-shard-page", "editor"); // which themes ask for
    root()->SetProperty("padding-top", "48dp"); // the window's buttons
    std::vector<shard::contract::AudioTrackInfo> tracks(4);
    for (int i = 0; i < 4; ++i) {
      tracks[static_cast<size_t>(i)].streamIndex = i + 1;
      tracks[static_cast<size_t>(i)].audioIndex = i;
    }
    State state = separateAudio(splitLinkedClips(splitLinkedClips(createState(60, tracks), 20), 40));
    state = deleteClip(state, kVideo, state.video[1].id);
    state = updateAudioTrack(updateAudioTrack(state, 2, {.muted = true}), 3, {.included = false});
    state.selection = Selection{kVideo, state.video[0].id};
    add(state, "330dp").setPlayhead(55);

    state.selection = Selection{1, trackClips(state, 1)[0].id};
    mixed = &add(state, "150dp");
    mixed->setAudioCollapsed(true);
    mixed->setSnapping(true);
  }
  // Once it is laid out.
  void drag()
  {
    const double y = mixed->metrics().ruler + mixed->lanes()[0].height / 2;
    mixed->press({mixed->xOf(45), y});
    mixed->move({mixed->xOf(35), y});
    mixed->move({mixed->xOf(25.02), y});
    CHECK(mixed->guide().has_value());
  }

private:
  editor::TimelineControl& add(const editor::State& state, const char* height)
  {
    Rml::ElementPtr made = root()->GetOwnerDocument()->CreateElement("shard-timeline");
    made->SetProperty("height", height);
    made->SetProperty("margin-bottom", "12dp");
    auto& element = static_cast<editor::TimelineElement&>(*root()->AppendChild(std::move(made)));
    editor::PeakMap peaks;
    for (int track = 1; track <= 4; ++track) {
      std::vector<float> loudness(600);
      for (size_t i = 0; i < loudness.size(); ++i)
        loudness[i] = static_cast<float>((i * static_cast<size_t>(track) / 5) % 10) / 10;
      peaks[track] = std::make_shared<editor::Peaks>(60, std::move(loudness));
    }
    element.setPeaks(peaks);
    element.setDroppedFrames({{.start = 42, .end = 44, .cause = "gpu_starved"}});
    element.control().setAudioCollapsed(false);
    element.control().setState(state);
    return element.control();
  }
  editor::TimelineControl* mixed = nullptr;
};
Timelines* g_timelines = nullptr;

void compare(Runtime& ui, const std::string& name)
{
  PixelImage now;
  CHECK(ui.readPixels(now));
  const auto write = [&](const PixelImage& pixels, const fs::path& path) {
    shard::media::Image image;
    image.width = pixels.width;
    image.height = pixels.height;
    image.bgra = pixels.rgba;
    for (size_t i = 0; i + 3 < image.bgra.size(); i += 4) {
      std::swap(image.bgra[i], image.bgra[i + 2]);
      image.bgra[i + 3] = 255;
    }
    std::string error;
    CHECK(services::writePng(image, utf8(path), error));
  };
  const fs::path golden = here() / "golden" / (name + ".png");
  if (const char* update = std::getenv("SHARD_UPDATE_GOLDENS"); update && *update == '1') {
    write(now, golden);
    return;
  }
  const std::string bytes = readFile(golden);
  PixelImage wanted;
  CHECK(decodeImage(bytes.data(), bytes.size(), wanted));
  CHECK_EQ(wanted.width, now.width);
  CHECK_EQ(wanted.height, now.height);
  if (wanted.rgba.size() != now.rgba.size())
    return;
  // Edges of text and curves may differ a little between compilers.
  size_t different = 0;
  PixelImage marked = now;
  for (size_t i = 0; i + 3 < now.rgba.size(); i += 4) {
    int most = 0;
    for (size_t c = 0; c < 3; ++c)
      most = std::max(most, std::abs(now.rgba[i + c] - wanted.rgba[i + c]));
    if (most > 12) {
      ++different;
      marked.rgba[i] = 255;
      marked.rgba[i + 1] = marked.rgba[i + 2] = 0;
    }
  }
  const double share = static_cast<double>(different) * 4 / static_cast<double>(now.rgba.size());
  CHECK(share < 0.002);
  if (share >= 0.002) {
    const fs::path folder = fs::current_path() / "golden-differences";
    fs::create_directories(folder);
    write(now, folder / (name + ".png"));
    write(marked, folder / (name + "-marked.png"));
    std::fprintf(stderr, "%s: %.2f%% of the picture changed, see %s\n", name.c_str(), share * 100, utf8(folder).c_str());
  }
}

} // namespace

void themetest::testBuiltins(Runtime& ui, bool pictures)
{
  if (pictures) {
    ui.router().add("theme-board", [] { return std::make_unique<Board>(); });
    ui.router().add("theme-timelines", [] {
      auto page = std::make_unique<Timelines>();
      g_timelines = page.get();
      return page;
    });
  }
  const fs::path custom = fs::path(ui.options().userData) / "Themes" / "custom.css";
  for (const std::string theme : {"default", "oled", "midnight", "sample"}) {
    // The sample asks for fonts that are not installed everywhere.
    if (theme == "sample")
      shardtest::writeFile(custom, ":root { --font-ui: Inter }");
    CHECK(app::themes().show(theme));
    if (theme != "sample") {
      CHECK_EQ(app::themes().notes().size(), size_t{0});
      testReadable(theme);
    }
    testWidth(ui, theme);
    if (!pictures)
      continue;
    ui.router().go("theme-board");
    ui.step(0.02);
    ui.step(0.5); // transitions
    clickAt(ui, centre(find(ui, "#board-select")));
    for (int i = 0; i < 20; ++i)
      ui.step(0.05);
    CHECK_EQ(count(ui, ".overlays .menu"), 1);
    compare(ui, theme);
    Overlays::get().closePopovers();

    ui.router().go("theme-timelines");
    ui.step(0.02);
    g_timelines->drag();
    ui.step(0.5);
    ui.step(0.02);
    compare(ui, theme + "-timeline");
    ui.router().go("theme-board");
    ui.step(0.02);
  }
  fs::remove(custom);
  CHECK(app::themes().show("default"));
}
