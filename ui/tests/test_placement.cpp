// Remembered window places against monitors that changed since.
#include "platform/placement.h"
#include "test_util.h"

using namespace shard::ui;

namespace {

bool same(const SDL_Rect& a, const SDL_Rect& b) { return SDL_RectsEqual(&a, &b); }

Placement at(SDL_Rect r, float scale = 1)
{
  Placement p;
  p.normal = r;
  p.scale = scale;
  return p;
}

} // namespace

void testPlacement()
{
  // A desk: a large monitor with 125 %, a smaller one to its left with 100 %.
  const DisplayArea large = {{0, 0, 2560, 1380}, 1.25f}, small = {{-1920, 183, 1920, 1032}, 1.f};
  const std::vector<DisplayArea> both = {large, small}, one = {large};

  // Nothing changed: not a pixel moves, wherever the user put it.
  for (const SDL_Rect r : {SDL_Rect{200, 150, 1600, 1000}, SDL_Rect{2300, 900, 1600, 1000}, SDL_Rect{-8, -8, 1296, 1388}, SDL_Rect{-900, 200, 1700, 900}}) {
    const Placement p = at(r, displayOf(r, both).scale);
    CHECK(same(fitPlacement(p, both).normal, r));
  }
  CHECK(same(fitPlacement(at({-1800, 200, 1200, 800}), both).normal, {-1800, 200, 1200, 800}));
  // Across both monitors.
  CHECK(same(fitPlacement(at({-1900, 200, 4400, 980}, 1.25f), both).normal, {-1900, 200, 4400, 980}));

  // The left monitor is gone: in the middle of the other, as large to the eye.
  CHECK(same(fitPlacement(at({-1800, 200, 1200, 800}), one).normal, {530, 190, 1500, 1000}));
  // Files from before the scale was saved.
  CHECK(same(fitPlacement(at({-1800, 200, 1200, 800}, 0), one).normal, {680, 290, 1200, 800}));
  // The nearest of those left.
  const std::vector<DisplayArea> three = {large, {{4000, 0, 1920, 1080}, 1.f}};
  CHECK(fitPlacement(at({6000, 100, 800, 600}), three).normal.x == 4000 + (1920 - 800) / 2);

  // Another scale on the same monitor.
  CHECK(same(fitPlacement(at({100, 100, 1000, 800}), one).normal, {100, 100, 1250, 1000}));
  // A smaller resolution.
  const std::vector<DisplayArea> laptop = {{{0, 0, 1920, 1032}, 1.25f}};
  CHECK(same(fitPlacement(at({100, 50, 2400, 1300}, 1.25f), laptop).normal, {0, 0, 1920, 1032}));
  CHECK(same(fitPlacement(at({1500, 900, 1000, 800}, 1.25f), laptop).normal, {1500, 900, 1000, 800}));
  CHECK(same(fitPlacement(at({1500, 1010, 1000, 800}, 1.25f), laptop).normal, {920, 232, 1000, 800})); // only the edge would show
  CHECK(same(fitPlacement(at({100, -300, 1000, 800}, 1.25f), laptop).normal, {100, 0, 1000, 800}));    // no title bar

  // A snapped window goes back to its half, unless that half is no more.
  Placement half = at({300, 200, 1200, 800}, 1.25f);
  half.snapped = SDL_Rect{-8, 0, 1296, 1388};
  CHECK(fitPlacement(half, both).snapped && same(*fitPlacement(half, both).snapped, *half.snapped));
  CHECK(!fitPlacement(half, laptop).snapped);
  half = at({-1700, 300, 1200, 800});
  half.snapped = SDL_Rect{-968, 183, 976, 1040};
  CHECK(fitPlacement(half, both).snapped.has_value());
  CHECK(!fitPlacement(half, one).snapped);

  // There and back through a file.
  const shardtest::TempDir folder;
  const std::string file = (folder.path / "window.json").string();
  CHECK(!readPlacement(file) && !readPlacement(""));
  half.maximized = true;
  writePlacement(file, half);
  const auto read = readPlacement(file);
  CHECK(read && same(read->normal, half.normal) && read->snapped && same(*read->snapped, *half.snapped) && read->scale == 1.f && read->maximized);
  shardtest::writeFile(file, R"({"x":200,"y":150,"width":760,"height":560,"maximized":false})"); // before this file had a scale
  CHECK(readPlacement(file) && readPlacement(file)->scale == 0);
  for (const char* broken : {"", "[]", "{", R"({"x":1,"y":1,"width":5,"height":5})", R"({"x":"1","width":null})"}) {
    shardtest::writeFile(file, broken);
    CHECK(!readPlacement(file));
  }
  CHECK(same(fitPlacement(at({1, 2, 300, 400}), {}).normal, {1, 2, 300, 400}));

  // What a window goes back to from maximised. The size can come first.
  FloatingRect rect;
  rect.floating({100, 100, 800, 600}, 1000);
  rect.floating({0, 0, 2560, 1380}, 5000);
  rect.fixed(5010);
  CHECK(same(rect.rect(), {100, 100, 800, 600}));
  // And last, on the way back.
  rect.floating({0, 0, 2560, 1380}, 9000);
  rect.floating({100, 100, 800, 600}, 9020);
  rect.floating({100, 100, 800, 600}, 9500);
  rect.floating({100, 100, 900, 700}, 9600); // the user resizes it
  rect.floating({100, 100, 950, 750}, 9620);
  CHECK(same(rect.rect(), {100, 100, 950, 750}));
  rect.fixed(12000);
  rect.fixed(13000);
  CHECK(same(rect.rect(), {100, 100, 950, 750}));
  FloatingRect opened; // maximised from the start
  opened.floating({10, 20, 800, 600}, 100);
  opened.floating({0, 0, 1920, 1032}, 110);
  opened.fixed(120);
  CHECK(same(opened.rect(), {10, 20, 800, 600}));
}
