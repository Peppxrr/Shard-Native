// The developer console in the app shell: following, scrolling, the details
// of a line, and that a full log stays cheap.
//
//   test_console_page [folder]   also writes pictures of what it opened
#include "page_test.h"

#include <chrono>

using namespace pagetest;
using namespace Rml::Input;

namespace {

using Line = contract::DevConsoleLine;

int64_t g_next = 100; // ids after the ones of the sample history

std::vector<Line> lines(size_t count, const std::string& text, const std::string& severity = "info")
{
  std::vector<Line> out(count);
  for (Line& line : out) {
    line.id = g_next++;
    line.t = 1'797'511'500'000.0 + static_cast<double>(g_next);
    line.level = "app";
    line.severity = severity;
    line.text = text + " " + std::to_string(*line.id);
  }
  return out;
}

void feed(Runtime& ui, std::vector<Line> batch)
{
  app::services().diagnostics().consoleLines.emit(batch);
  ui.step(0.02);
}

Rml::Element* list(Runtime& ui) { return uitest::find(ui, "#console-list"); }

// The lines in view, from top to bottom.
std::vector<std::string> rows(Runtime& ui)
{
  Rml::ElementList all;
  ui.document()->QuerySelectorAll(all, ".log__row");
  const dom::Rect frame = dom::rectOf(list(ui));
  std::vector<std::pair<float, std::string>> found;
  for (Rml::Element* row : all) {
    const dom::Rect at = dom::rectOf(row);
    if (row->IsVisible() && at.y >= frame.y - 1 && at.bottom() <= frame.bottom() + 1)
      found.emplace_back(at.y, dom::textOf(row->QuerySelector(".log__message")));
  }
  std::sort(found.begin(), found.end());
  std::vector<std::string> out;
  for (auto& [y, text] : found)
    out.push_back(std::move(text));
  return out;
}

std::string last() { return std::to_string(g_next - 1); }

void testFollowing(Runtime& ui)
{
  CHECK(!rows(ui).empty()); // the history
  feed(ui, lines(300, "message"));
  CHECK(rows(ui).back().ends_with(last()));
  CHECK(!visible(ui, "#console-latest"));
  // Only what is in view exists.
  CHECK(uitest::count(ui, ".log__row") < 60);

  Rml::Element* scroll = list(ui);
  scroll->SetScrollTop(scroll->GetScrollTop() - 400);
  ui.step(0.05);
  const auto before = rows(ui);
  CHECK(!before.back().ends_with(last()));
  CHECK(visible(ui, "#console-latest"));
  feed(ui, lines(50, "later"));
  CHECK(rows(ui) == before); // stays where the user is
  uitest::click(ui, "#console-latest");
  ui.step(0.05);
  CHECK(rows(ui).back().ends_with(last()));
  CHECK(!visible(ui, "#console-latest"));
}

void testPause(Runtime& ui)
{
  uitest::click(ui, "#console-pause");
  const auto before = rows(ui);
  feed(ui, lines(12, "held back"));
  CHECK(rows(ui) == before);
  CHECK(dom::textOf(uitest::find(ui, "[data-shard-slot=\"console-live-state\"]")).find("12 new messages") != std::string::npos);
  CHECK_EQ(uitest::attribute(ui, ".console", "data-stream-state"), std::string("paused"));
  list(ui)->Focus();
  uitest::key(ui, KI_SPACE);
  ui.step(0.05);
  CHECK(rows(ui).back().ends_with(last()));
}

void testFilters(Runtime& ui)
{
  feed(ui, lines(3, "disk is full", "error"));
  uitest::key(ui, KI_OEM_2); // "/"
  CHECK(uitest::focused(ui).starts_with("input"));
  uitest::type(ui, "disk");
  ui.step(0.05);
  CHECK_EQ(rows(ui).size(), size_t(3));
  CHECK_EQ(uitest::attribute(ui, ".log__row[data-severity=\"error\"]", "data-source"), std::string("app"));

  // The chosen line stays in view when the search ends.
  uitest::click(ui, ".log__row[data-severity=\"error\"]");
  ui.step(0.05);
  CHECK(visible(ui, ".console__details"));
  picture(ui, "console-details");
  feed(ui, lines(400, "much later"));
  uitest::click(ui, "#console-search input");
  uitest::key(ui, KI_ESCAPE);
  ui.step(0.05);
  const auto shown = rows(ui);
  CHECK(std::any_of(shown.begin(), shown.end(), [](const std::string& text) { return text.starts_with("disk is full"); }));
  CHECK(visible(ui, ".log__row[aria-selected=\"true\"]"));

  // The keyboard moves through the list.
  list(ui)->Focus();
  const std::string text = uitest::attribute(ui, "#console-text", "value");
  uitest::key(ui, KI_DOWN);
  CHECK(uitest::attribute(ui, "#console-text", "value") != text);
  uitest::key(ui, KI_ESCAPE);
  CHECK(!visible(ui, ".console__details"));
  uitest::key(ui, KI_END);
  ui.step(0.05);
  CHECK(rows(ui).back().ends_with(last()));
}

void testActions(Runtime& ui)
{
  // Narrow windows have an icon in place of the button.
  uitest::click(ui, visible(ui, "#console-export") ? "#console-export" : ".console__export-icon");
  ui.step(0.1);
  picture(ui, "console-exported");
  CHECK(dom::textOf(uitest::find(ui, "[data-shard-slot=\"console-feedback\"]")).starts_with("Full session saved to"));
  uitest::click(ui, "[data-event-click=\"clear\"]");
  ui.step(0.05);
  CHECK(rows(ui).empty());
  CHECK(visible(ui, "[data-shard-slot=\"console-empty\"]"));
  picture(ui, "console-cleared");
  feed(ui, lines(1, "back"));
  CHECK_EQ(rows(ui).size(), size_t(1));
}

double frame(Runtime& ui)
{
  const auto start = std::chrono::steady_clock::now();
  ui.step(0.016);
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void testFullLog(Runtime& ui)
{
  feed(ui, lines(20000, "a line as long as the capture core usually writes them, with some numbers: 60.0 fps, 0 dropped, encode 2.4 ms"));
  CHECK_EQ(rows(ui).back().ends_with(last()), true);
  CHECK(uitest::count(ui, ".log__row") < 60);

  double scrolling = 0, adding = 0;
  Rml::Element* scroll = list(ui);
  for (int i = 0; i < 30; ++i) {
    scroll->SetScrollTop(scroll->GetScrollTop() - 137);
    scrolling += frame(ui);
  }
  const auto before = rows(ui);
  feed(ui, lines(40, "new")); // 40 old ones are dropped at the top
  CHECK(rows(ui) == before);
  list(ui)->Focus();
  uitest::key(ui, KI_END);
  for (int i = 0; i < 30; ++i) {
    app::services().diagnostics().consoleLines.emit(lines(20, "burst"));
    adding += frame(ui);
  }
  CHECK(rows(ui).back().ends_with(last()));
  std::printf("20,000 lines: %.1f ms per scrolled frame, %.1f ms per frame with 20 new lines (drawn on the CPU)\n", scrolling / 30, adding / 30);
  // Far from the limit of a frame on the graphics card, and generous here
  // because the pixels are drawn on the CPU and machines differ.
  CHECK(scrolling / 30 < 200);
  CHECK(adding / 30 < 200);
}

} // namespace

int main(int argc, char** argv)
{
  if (argc > 1)
    g_pictures = argv[1];
  for (const auto& [width, height] : {std::pair(1600, 1000), std::pair(700, 800)})
    run("empty", width, height, [](Runtime& ui) {
      ui.router().go("console");
      ui.step(0.1);
      testFollowing(ui);
      testPause(ui);
      testFilters(ui);
      testActions(ui);
      testFullLog(ui);
    });
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
