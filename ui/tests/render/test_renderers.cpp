// Draws the same pages with every renderer and compares the pictures with those
// of the first: Direct3D on the graphics card and on the CPU, and OpenGL.
// `test_renderers DIR` writes them to DIR. Shows no window.
#include "effects.h"

#include "app/app.h"
#include "render/image_decode.h"
#include "runtime/app_entry.h"
#include "test_util.h"
#include "widgets/gallery.h"
#include "widgets/widgets.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace {

using namespace shard;
using namespace shard::ui;

struct Kind {
  const char* name;
  bool software, opengl;
};
#ifdef _WIN32
constexpr Kind kKinds[] = {{"d3d11", false, false}, {"d3d11-cpu", true, false}, {"opengl", false, true}};
#else
constexpr Kind kKinds[] = {{"opengl", false, true}, {"opengl-cpu", true, true}};
#endif

// Where shapes are turned or scaled, two renderers may put the edge of one a
// pixel apart. More than this share of visibly different pixels is a mistake.
constexpr double kAllowed = 0.001;

struct Shot {
  const char* name;
  const char* route; // empty: the effects page
  const char* scenario;
  int width, height;
  float scale;
};

constexpr Shot kShots[] = {
    {"effects", "", "", effects::kWidth, effects::kHeight, 1.f},
    {"effects-150", "", "", effects::kWidth * 3 / 2, effects::kHeight * 3 / 2, 1.5f},
    {"gallery", "gallery", "replay", 1280, 3600, 1.f},
    {"capture", "capture", "replay", 1280, 800, 1.f},
    {"capture-125", "capture", "problems", 1600, 1000, 1.25f},
    {"library", "library", "replay", 1280, 800, 1.f},
    {"library-125", "library", "replay", 1600, 1000, 1.25f},
    {"games", "games", "replay", 1280, 800, 1.f},
    {"editor", "editor", "replay", 1280, 800, 1.f},
    {"console", "console", "replay", 1280, 800, 1.f},
    {"settings", "settings", "replay", 1280, 1800, 1.f},
};

bool draw(const Kind& kind, const Shot& shot, PixelImage& out, std::string& api)
{
  RuntimeOptions options;
  options.assets = SHARD_TEST_ASSETS;
  options.offscreen = true;
  options.software = kind.software;
  options.opengl = kind.opengl;
  options.width = shot.width;
  options.height = shot.height;
  options.scale = shot.scale;
  if (*shot.scenario)
    options.fixture = {{"scenario", shot.scenario}};
  std::string error;
  const auto ui = Runtime::create(options, error);
  if (!ui) {
    std::printf("%s: %s\n", kind.name, error.c_str());
    api = error;
    return false;
  }
  registerWidgets(*ui);
  std::unique_ptr<effects::Page> page;
  if (*shot.route) {
    registerApp(*ui);
    registerGallery(*ui);
    ui->step(0.02);
    ui->router().go(shot.route);
    // Pictures are loaded by other threads, which a busy machine may hold up.
    for (int calm = 0, frame = 0; calm < 12 && frame < 5000; ++frame) {
      ui->step(0.02);
      calm = runtime::detail::quiet() ? calm + 1 : 0;
      if (calm == 0)
        SDL_Delay(2);
    }
  } else {
    page = std::make_unique<effects::Page>(*ui);
    CHECK(page->complete());
  }
  CHECK(ui->readPixels(out));
  CHECK_EQ(ui->problems(), 0);
  api = ui->renderer().stats().api + ", " + ui->renderer().stats().adapter;
  page.reset();
  if (*shot.route)
    releaseApp();
  return true;
}

struct Difference {
  int largest = 0, x = 0, y = 0;
  size_t any = 0, visible = 0; // pixels that differ at all, and by more than 8 of 255
};

Difference compare(const PixelImage& a, const PixelImage& b)
{
  Difference d;
  for (size_t i = 0; i < a.rgba.size(); i += 4) {
    int worst = 0;
    for (size_t c = 0; c < 4; ++c)
      worst = std::max(worst, std::abs(a.rgba[i + c] - b.rgba[i + c]));
    d.any += worst > 0;
    d.visible += worst > 8;
    if (worst > d.largest) {
      const int at = static_cast<int>(i / 4);
      d = {worst, at % a.width, at / a.width, d.any, d.visible};
    }
  }
  return d;
}

} // namespace

int main(int argc, char** argv)
{
  const std::string folder = argc > 1 ? argv[1] : "";
  bool named = false;
  for (const Shot& shot : kShots) {
    PixelImage reference;
    for (const Kind& kind : kKinds) {
      PixelImage image;
      std::string api;
      if (!draw(kind, shot, image, api)) {
        // Windows itself only has OpenGL 1.1. Without a graphics driver there
        // is no second renderer to compare with.
        CHECK(kind.opengl && !reference.rgba.empty() && api.find("OpenGL driver has no") != std::string::npos);
        continue;
      }
      if (!folder.empty())
        CHECK(encodePng(folder + "/" + shot.name + "-" + kind.name + ".png", image));
      if (!named)
        std::printf("%s: %s\n", kind.name, api.c_str());
      if (reference.rgba.empty()) {
        reference = std::move(image);
        continue;
      }
      CHECK_EQ(image.rgba.size(), reference.rgba.size());
      if (image.rgba.size() != reference.rgba.size())
        continue;
      const Difference d = compare(reference, image);
      std::printf("%-12s %-10s largest difference %3d at %d,%d; %.3f %% of the pixels differ, %zu by more than 8\n", shot.name, kind.name,
                  d.largest, d.x, d.y, 100.0 * static_cast<double>(d.any) / static_cast<double>(image.rgba.size() / 4), d.visible);
      CHECK(static_cast<double>(d.visible) <= kAllowed * static_cast<double>(image.rgba.size() / 4));
    }
    named = true;
  }
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
