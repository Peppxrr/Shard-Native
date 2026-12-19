// What the developer console shows: filters, the limit, pausing.
#include "test_util.h"

#include "app/pages/console/log_view.h"

using namespace shard::ui::app::console;

namespace {

Line line(int64_t id, const std::string& text, const std::string& level = "app", const std::string& severity = "info")
{
  Line out;
  out.id = id;
  out.t = 1'797'511'500'000.0 + static_cast<double>(id);
  out.level = level;
  out.text = text;
  out.severity = severity;
  if (level == "core")
    out.stream = "stderr";
  return out;
}

void testFilters()
{
  LogView log;
  log.load({line(1, "Shard started"), line(2, "[warn] queue is full", "core", "warn"), line(3, "ring.stats {\"secondsBuffered\":1}", "event", "debug"),
            line(4, "getState ok", "rpc", "debug")});
  CHECK_EQ(log.total(), size_t(4));
  CHECK_EQ(log.size(), size_t(3)); // without the state of the buffer

  Filters filters;
  filters.bufferStats = true;
  log.setFilters(filters);
  CHECK_EQ(log.size(), size_t(4));
  filters.source = "core";
  log.setFilters(filters);
  CHECK_EQ(log.size(), size_t(1));
  CHECK_EQ(*log.at(0).id, int64_t(2));
  filters.source = "core.stdout";
  log.setFilters(filters);
  CHECK_EQ(log.size(), size_t(0));
  filters = {.severity = "debug", .bufferStats = true};
  log.setFilters(filters);
  CHECK_EQ(log.size(), size_t(2));
  filters = {.text = "QUEUE"};
  log.setFilters(filters);
  CHECK_EQ(log.size(), size_t(1));
  CHECK_EQ(log.find(2), size_t(0));
  CHECK_EQ(log.find(1), log.size());
  // New lines go through the same filter.
  log.add({line(5, "queue empty"), line(6, "something else")});
  CHECK_EQ(log.size(), size_t(2));
  CHECK_EQ(log.matching().size(), size_t(2));
  CHECK_EQ(log.total(), size_t(6));

  // Kept between runs; nonsense in the file is ignored.
  filters = {"core.stderr", "warn", "queue", true};
  CHECK(filtersFrom(toJson(filters)) == filters);
  CHECK(filtersFrom({{"source", "fridge"}, {"severity", 4}, {"text", nullptr}}) == Filters{});
  CHECK(filtersFrom(nullptr) == Filters{});
}

void testHistory()
{
  LogView log;
  log.load({line(0, "1,000 older lines were removed."), line(1001, "a"), line(1002, "b")});
  CHECK_EQ(log.notice(), std::string("1,000 older lines were removed."));
  CHECK_EQ(log.total(), size_t(2));
  // The first batch can hold lines the history had already.
  log.add({line(1002, "b"), line(1003, "c")});
  CHECK_EQ(log.total(), size_t(3));
  log.clear();
  CHECK_EQ(log.total(), size_t(0));
  CHECK_EQ(log.notice(), std::string());
  log.add({line(1003, "c"), line(1004, "d")});
  CHECK_EQ(log.total(), size_t(1));
}

void testLimit()
{
  LogView log;
  log.setFilters({.severity = "warn"});
  std::vector<Line> lines;
  for (int64_t i = 1; i <= static_cast<int64_t>(LogView::kLimit); ++i)
    lines.push_back(line(i, "line", "app", i % 2 ? "warn" : "info"));
  CHECK_EQ(log.add(lines), size_t(0));
  CHECK_EQ(log.size(), LogView::kLimit / 2);
  // Four old lines go, two of them were visible.
  const auto next = static_cast<int64_t>(LogView::kLimit);
  CHECK_EQ(log.add({line(next + 1, "n"), line(next + 2, "n"), line(next + 3, "n"), line(next + 4, "n")}), size_t(2));
  CHECK_EQ(log.total(), LogView::kLimit);
  CHECK_EQ(*log.at(0).id, int64_t(5));
}

void testPause()
{
  LogView log;
  log.load({line(1, "a")});
  log.setPaused(true);
  log.add({line(2, "b"), line(3, "c")});
  CHECK_EQ(log.size(), size_t(1));
  CHECK_EQ(log.waiting(), size_t(2));
  log.setFilters({.text = "b"}); // only what was there
  CHECK_EQ(log.size(), size_t(0));
  log.setFilters({});
  log.setPaused(false);
  CHECK_EQ(log.size(), size_t(3));
  CHECK_EQ(log.waiting(), size_t(0));
}

void testRows()
{
  CHECK_EQ(rowText("a\r\n\tb"), std::string("a   b"));
  const std::string longText = std::string(799, 'x') + "\xc3\xa9 and more";
  CHECK_EQ(rowText(longText), std::string(799, 'x')); // not half a character
  CHECK_EQ(rowText("\xc3\xa9"), std::string("\xc3\xa9"));
  CHECK_EQ(clockTime(1'797'511'500'123.0).substr(2, 1), std::string(":"));
  CHECK_EQ(clockTime(1'797'511'500'123.0).substr(8), std::string(".123"));
  CHECK_EQ(sourceLabel(line(1, "x", "core")), std::string("Core stderr"));
  Line plain = line(1, "failed to open the file");
  plain.severity.reset();
  CHECK_EQ(severityOf(plain), std::string("error"));
}

} // namespace

int main()
{
  testFilters();
  testHistory();
  testLimit();
  testPause();
  testRows();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
