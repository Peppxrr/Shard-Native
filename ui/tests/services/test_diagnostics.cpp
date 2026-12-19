// Developer console, session logs and the diagnostics bundle.
#include "tests.h"

#include "services/dev_console.h"
#include "services/diagnostics_bundle.h"
#include "services/perf_timeline.h"
#include "services/text.h"

#include <zlib.h>

#include <filesystem>
#include <fstream>
#include <sstream>

using namespace shard::ui::services;
using nlohmann::json;
using shard::contract::DevConsoleLine;
namespace fs = std::filesystem;

namespace {

std::vector<json> readJsonLines(const std::string& path)
{
  const std::string text = readTextFile(path).value_or("");
  CHECK(text.empty() || text.back() == '\n'); // ends on a whole record
  std::vector<json> out;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);)
    out.push_back(json::parse(line));
  return out;
}

int countFiles(const fs::path& directory, const std::string& part)
{
  int count = 0;
  for (const auto& entry : fs::directory_iterator(directory))
    count += fromPath(entry.path().filename()).find(part) != std::string::npos;
  return count;
}

void testSeverity()
{
  const auto is = [](const char* text, const char* severity) { CHECK_EQ(classifySeverity(text), std::string(severity)); };
  is("[obs][error] device lost", "error");
  is("ERROR: no device", "error");
  is("thing failed to open", "error");
  is("Could not  load x", "error");
  is("failure_reason=none hook_failed=false", "info");
  is("unable to", "info");
  is("[capture-health][warning] slow", "warn");
  is("warning: deprecated", "warn");
  is("forewarning: none", "info");
  is("[trace] x", "debug");
  is("capture health stable", "info");
}

void testFilter()
{
  const auto line = [](int64_t id, const char* level, const char* stream, const char* severity, const char* text) {
    DevConsoleLine out;
    out.id = id;
    out.t = 0;
    out.level = level;
    if (*stream)
      out.stream = stream;
    if (*severity)
      out.severity = severity;
    out.text = text;
    return out;
  };
  const std::vector<DevConsoleLine> lines = {
      line(0, "app", "", "warn", "The in-memory history limit removed"),
      line(1, "core", "stdout", "info", "PORT 4567"),
      line(2, "core", "stderr", "", "[warn] Slow Frame"),
      line(3, "rpc", "", "error", "RPC timeout: ping"),
  };
  const auto ids = [&](const ConsoleFilter& filter) {
    std::string out;
    for (const auto& hit : filterConsoleLines(lines, filter))
      out += std::to_string(*hit.id);
    return out;
  };
  CHECK_EQ(ids({}), std::string("123"));
  CHECK_EQ(ids({"core", "", ""}), std::string("12"));
  CHECK_EQ(ids({"core.stderr", "", ""}), std::string("2"));
  CHECK_EQ(ids({"", "warn", ""}), std::string("2"));
  CHECK_EQ(ids({"", "", " slow frame "}), std::string("2"));
  CHECK_EQ(ids({"", "", "stdout"}), std::string("1"));
  CHECK_EQ(consoleText({lines[2], lines[3]}), std::string("1970-01-01T00:00:00.000Z [core.stderr] [warn] [warn] Slow Frame\n"
                                                          "1970-01-01T00:00:00.000Z [rpc] [error] RPC timeout: ping"));
}

void testHistory()
{
  const shardtest::TempDir temp;
  servicestest::TestLoop loop;
  Worker worker("test logs");
  DevConsole console(fromPath(temp.path), worker, loop.executor());
  int delivered = 0, batches = 0, notices = 0;
  const auto subscription = console.lines.subscribe([&](const std::vector<DevConsoleLine>& batch) {
    ++batches;
    for (const auto& line : batch)
      ++(line.id == 0 ? notices : delivered);
  });
  console.feed("core", "PORT 45678", "stdout");
  console.feed("core", "capture health stable", "stderr");
  console.feed("app", "marker");
  for (int i = 0; i < 20001; ++i)
    console.feed("core", "record-" + std::to_string(i), "stdout");
  auto visible = console.history();
  CHECK_EQ(visible.size(), size_t{20001}); // the notice and 20,000 lines
  CHECK(visible[0].id == 0 && visible[0].text.find("removed 4 older lines") != std::string::npos);
  CHECK(visible[1].id == 5 && visible.back().id == 20004);
  CHECK(loop.until([&] { return delivered == 20004; }));
  CHECK(batches < 2000); // a burst does not become one update per line
  CHECK_EQ(notices, 1);

  console.clear();
  CHECK(console.history().empty());
  console.log().flush();
  const auto stored = readJsonLines(console.log().path());
  CHECK_EQ(stored.size(), size_t{20004}); // clearing the view keeps the file
  CHECK(stored[0]["stream"] == "stdout" && stored[1]["stream"] == "stderr" && stored[1]["severity"] == "info");
}

void testExport()
{
  const shardtest::TempDir temp;
  servicestest::TestLoop loop;
  Worker worker("test logs");
  DevConsole console(fromPath(temp.path), worker, loop.executor());
  const std::string tree = "\xf0\x9f\x8c\xb2";
  const std::string target = fromPath(temp.path / "existing.jsonl");
  std::string error;
  writeFileAtomic(target, "old contents", error);
  console.feed("app", "one " + tree);
  console.feed("app", "two " + tree);
  console.exportTo(target);
  console.feed("app", "three");
  auto exported = readJsonLines(target);
  CHECK(exported.size() == 2 && exported[1]["text"] == "two " + tree);
  console.log().flush();
  CHECK_EQ(readJsonLines(console.log().path()).size(), size_t{3});

  // The running session must never be replaced, whatever its path is called.
  const fs::path source = toPath(console.log().path());
  CHECK_THROWS_MSG(console.exportTo(fromPath(source.parent_path() / "." / source.filename())), "Choose a different file");
  std::error_code ec;
  fs::create_hard_link(source, temp.path / "link.jsonl", ec);
  if (!ec)
    CHECK_THROWS_MSG(console.exportTo(fromPath(temp.path / "link.jsonl")), "Choose a different file");
  fs::create_directories(temp.path / "folder" / "x");
  CHECK_THROWS_MSG(console.exportTo(fromPath(temp.path / "folder")), "Could not export");
  CHECK_EQ(countFiles(temp.path, ".tmp"), 0);

  // The disk fills up: the console goes on in memory and says so.
  console.log().fail("disk full");
  console.log().fail("late error");
  CHECK(console.history().back().text.find("logging stopped; export is incomplete: disk full") != std::string::npos);
  console.feed("app", "still here");
  CHECK_EQ(console.history().back().text, std::string("still here"));
  CHECK_THROWS_MSG(console.exportTo(fromPath(temp.path / "new.jsonl")), "full-session log is incomplete");
  CHECK(!fs::exists(temp.path / "new.jsonl"));

  // No log folder at all.
  writeFileAtomic(fromPath(temp.path / "blocked"), "a file", error);
  DevConsole blocked(fromPath(temp.path / "blocked"), worker, loop.executor());
  CHECK(blocked.history().size() == 1 && blocked.history()[0].text.find("logging is unavailable") != std::string::npos);
}

void testRetention()
{
  const shardtest::TempDir temp;
  const fs::path logs = temp.path / "perf";
  fs::create_directories(logs);
  std::string error;
  for (int i = 0; i < 7; ++i) {
    const std::string path = fromPath(logs / ("perf-old-" + std::to_string(i) + ".jsonl"));
    writeFileAtomic(path, "{}\n", error);
    fs::last_write_time(toPath(path), fs::file_time_type::clock::now() - std::chrono::hours(i + 1));
  }
  writeFileAtomic(fromPath(logs / "notes.txt"), "keep", error);
  Worker worker("test logs");
  PerfTimeline timeline(fromPath(temp.path), worker);
  CHECK_EQ(countFiles(logs, "perf-old-"), 4);
  CHECK(fs::exists(logs / "notes.txt"));
  const auto prior = timeline.log().prior();
  CHECK(prior.size() == 4 && fileName(prior[0]) == "perf-old-0.jsonl");
  for (int i = 0; i < 3700; ++i) {
    shard::contract::PerfSample sample;
    sample.t = i;
    timeline.add(sample);
  }
  CHECK(timeline.samples().size() == 3600 && timeline.samples()[0].t == 100);
  timeline.log().flush();
  CHECK_EQ(readJsonLines(timeline.log().path()).size(), size_t{3700});
}

// Reads the archive back: enough of a reader to prove the writer.
std::vector<ZipMember> unzip(const std::string& zip)
{
  const auto number = [&](size_t at, int bytes) {
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i)
      value |= static_cast<uint32_t>(static_cast<unsigned char>(zip[at + static_cast<size_t>(i)])) << (8 * i);
    return value;
  };
  std::vector<ZipMember> members;
  const size_t end = zip.size() - 22;
  CHECK_EQ(number(end, 4), 0x06054b50u);
  size_t at = number(end + 16, 4);
  for (uint32_t i = 0; i < number(end + 10, 2); ++i) {
    CHECK_EQ(number(at, 4), 0x02014b50u);
    const uint32_t packed = number(at + 20, 4), size = number(at + 24, 4), nameLength = number(at + 28, 2);
    const uint32_t local = number(at + 42, 4);
    ZipMember member{zip.substr(at + 46, nameLength), std::string(size, '\0')};
    z_stream stream{};
    inflateInit2(&stream, -15);
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(zip.data() + local + 30 + nameLength));
    stream.avail_in = packed;
    stream.next_out = reinterpret_cast<Bytef*>(member.data.data());
    stream.avail_out = size;
    CHECK_EQ(inflate(&stream, Z_FINISH), Z_STREAM_END);
    inflateEnd(&stream);
    CHECK_EQ(crc32(0, reinterpret_cast<const Bytef*>(member.data.data()), size), static_cast<uLong>(number(at + 16, 4)));
    members.push_back(std::move(member));
    at += 46 + nameLength;
  }
  CHECK_EQ(at, end);
  return members;
}

void testBundle()
{
  const shardtest::TempDir temp;
  servicestest::TestLoop loop;
  std::string error;
  for (int i = 0; i < 3; ++i) {
    const std::string path = fromPath(temp.path / "developer-console" / ("dev-console-old-" + std::to_string(i) + ".jsonl"));
    writeFileAtomic(path, "{\"old\":" + std::to_string(i) + "}\n", error);
    fs::last_write_time(toPath(path), fs::file_time_type::clock::now() - std::chrono::hours(i + 1));
  }
  Worker worker("test logs");
  DevConsole console(fromPath(temp.path), worker, loop.executor());
  PerfTimeline timeline(fromPath(temp.path), worker);
  console.feed("core", "[warn] slow", "stderr");
  timeline.add({});

  DiagnosticsFacts facts;
  facts.appVersion = "1.2.3";
  facts.system = shard::ui::platform::readSystemInfo();
  facts.settings = shard::contract::makeDefaultSettings();
  facts.settings.storage.clipsDir = "D:\\secret folder";
  facts.launchMode = "normal";
  facts.fatal = "Core crashed 5 times. Restart the app.";
  const json info = diagnosticsSystemInfo(facts);
  CHECK(info["app"]["version"] == "1.2.3" && info["core"]["connected"] == false);
  CHECK(info["core"]["fatal"] == facts.fatal && info["settings"]["audioSources"] == 0);
  CHECK(info["recordingPrioritySummary"].is_object());
  CHECK(info.dump().find("secret folder") == std::string::npos);
  CHECK(!facts.system.cpu.empty() && facts.system.totalMb > 0 && facts.system.logicalCores > 0);

  shard::contract::ClipRecord clip;
  clip.path = "D:\\secret folder\\clips\\Game 1.mp4";
  const json clips = diagnosticsClips(std::vector(60, clip));
  CHECK(clips.size() == 50 && clips[0]["file"] == "Game 1.mp4" && clips[0]["game"].is_null());

  const auto members = unzip(zipMembers(diagnosticsMembers(info, clips, console.log(), timeline.log()), nowMs()));
  std::string names;
  for (const auto& member : members)
    names += member.name + ";";
  CHECK_EQ(names, std::string("README.txt;system-info.json;clips/recent-clips.json;logs/core-current.log;"
                              "logs/developer-console-current.jsonl;logs/developer-console-previous-1.jsonl;"
                              "logs/developer-console-previous-2.jsonl;perf/perf-current.jsonl;"));
  CHECK(members.size() == 8 && members[3].data.find(" core/warn [warn] slow\n") != std::string::npos);
  CHECK(members.size() == 8 && members[5].data == "{\"old\":0}\n");
  CHECK_EQ(unzip(zipMembers({{"empty.txt", ""}}, 0)).size(), size_t{1});

  CHECK(playbackReport("1", facts.system, {{"droppedFrames", 3}}).find("\"droppedFrames\": 3") != std::string::npos);
  CHECK_THROWS(playbackReport("1", facts.system, json::array()));
  CHECK_THROWS(playbackReport("1", facts.system, {{"x", std::string(20000, 'x')}}));
}

} // namespace

void servicestest::runDiagnosticsTests()
{
  testSeverity();
  testFilter();
  testHistory();
  testExport();
  testRetention();
  testBundle();
}
