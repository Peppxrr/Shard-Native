// Finding themes, collisions, option values, folder boundaries and watching.
// The cases are those of the old app's test-themes.
#include "theme_tests.h"

#include "themes/theme_store.h"
#include "themes/tree_watcher.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

using namespace shard::ui::themes;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

using shardtest::writeFile;

const ThemeDocument* byId(const std::vector<ThemeDocument>& list, const std::string& id)
{
  const auto it = std::find_if(list.begin(), list.end(), [&](const ThemeDocument& d) { return d.meta.id == id; });
  return it == list.end() ? nullptr : &*it;
}

void testDiscovery(const fs::path& dir)
{
  writeFile(dir / "Old Theme" / "theme.css", "/** @name Old reliable */\n:root { --accent:#abcdef }");
  writeFile(dir / "old-theme" / "theme.css", "/** @name Exact folder wins */");
  writeFile(dir / "default" / "theme.css", "body{display:none}");
  writeFile(dir / "broken" / "theme.json", "{\n\"schema\": 1,\n unfinished");
  writeFile(dir / "broken" / "theme.css", "");
  writeFile(dir / "no-sheet" / "theme.json", R"({"schema":1,"styles":["missing.css"]})");
  writeFile(dir / "future" / "theme.json", R"({"schema":1,"minShardVersion":"9.0.0"})");
  fs::copy(themetest::sample(), dir / "Sample", fs::copy_options::recursive);

  ThemeStore store(dir, "0.2.0");
  const auto list = store.list();
  CHECK_EQ(std::count_if(list.begin(), list.end(), [](const auto& d) { return d.meta.id == "old-theme"; }), 1);
  CHECK_EQ(byId(list, "old-theme")->meta.name, "Exact folder wins");
  CHECK(byId(list, "default") == nullptr);
  CHECK_EQ(byId(list, "broken")->meta.error.value_or(""), "theme.json is not valid JSON, see line 3.");
  CHECK(byId(list, "no-sheet")->meta.error.value_or("").find("missing.css") != std::string::npos);
  CHECK_EQ(byId(list, "future")->meta.error.value_or(""), "Requires Shard 9.0.0 or newer.");
  CHECK_EQ(store.read("old-theme")->meta.name, "Exact folder wins");
  CHECK(!store.read("default"));
  CHECK(!store.read("../../outside"));
  CHECK_THROWS_MSG(store.read("broken"), "not valid JSON");

  const auto theme = store.read("sample");
  CHECK_EQ(theme->meta.name, "Sample");
  CHECK_EQ(theme->sheets.size(), size_t{2});
  CHECK_EQ(theme->sheets[1].path, "Sample/pages.css");
  CHECK(!theme->sheets[1].native);
  // The Appearance page shows the options in the order the author chose.
  std::string order;
  for (const auto& [name, option] : theme->options)
    order += name + " ";
  CHECK_EQ(order, "accent text-size navigation compact corners constellations ");
  CHECK_THROWS_MSG(ThemeStore(dir, "0.1.4").read("sample"), "Requires Shard 0.1.5");
}

// A name that cannot be written as text must not take the others with it.
void testNames(const fs::path& dir)
{
#ifdef _WIN32
  const fs::path bad = dir / (std::wstring(L"bad ") + wchar_t(0xD800));
#else
  const fs::path bad = dir / "bad \xFF";
#endif
  std::error_code ec;
  fs::create_directories(bad, ec);
  CHECK(!ec);
  ThemeStore store(dir, "0.2.0");
  CHECK(byId(store.list(), "sample") != nullptr);
  CHECK(byId(store.list(), "bad") == nullptr);
  CHECK(store.read("sample").has_value());
  fs::remove(bad, ec);
}

// Small files that would keep the app busy or use up its stack.
void testHostileFiles(const fs::path& dir)
{
  const auto nested = [](int depth) {
    std::string text = R"({"schema":1,"settings":)";
    for (int i = 0; i < depth; ++i)
      text += R"({"a":[)";
    text += "1";
    for (int i = 0; i < depth; ++i)
      text += "]}";
    return text + "}";
  };
  writeFile(dir / "deep" / "theme.json", nested(6000));
  writeFile(dir / "nested" / "theme.json", nested(15)); // wrong, but for another reason
  // Long comments and empty sheets, where the name is looked for.
  const std::string large(1'900'000, '\n');
  writeFile(dir / "lines.css", large);
  writeFile(dir / "open.css", "/** @name" + large);
  writeFile(dir / "comment.css", " \n/** @name Long * @author Me" + large + "x*/");
  writeFile(dir / "spaces.css", "/** @name" + std::string(1'900'000, ' ') + "*/");
  writeFile(dir / "later.css", ".a {}\n/** @name Not at the start */");

  ThemeStore store(dir, "0.2.0");
  const double start = themetest::cpuSeconds();
  const auto list = store.list();
  CHECK(themetest::cpuSeconds() - start < 4);
  CHECK_EQ(byId(list, "deep")->meta.error.value_or(""), "theme.json is nested too deep.");
  CHECK_EQ(byId(list, "nested")->meta.error.value_or(""), "Expected an object.");
  CHECK_EQ(byId(list, "lines")->meta.name, "lines");
  CHECK_EQ(byId(list, "open")->meta.name, "open");
  CHECK_EQ(byId(list, "comment")->meta.name, "Long");
  CHECK_EQ(byId(list, "comment")->meta.author, "Me");
  CHECK_EQ(byId(list, "spaces")->meta.name, "spaces");
  CHECK_EQ(byId(list, "later")->meta.name, "later");
  for (const char* name : {"lines.css", "open.css", "comment.css", "spaces.css", "later.css"})
    CHECK(!byId(list, fs::path(name).stem().string())->meta.error);

  writeFile(dir / "heavy" / "theme.json", R"({"schema":1,"styles":["a.css","a.css","a.css","a.css","a.css"]})");
  writeFile(dir / "heavy" / "a.css", large);
  CHECK_THROWS_MSG(store.read("heavy"), "8 MB together");

  // The saved values of all themes are no reason to lose a theme either.
  writeFile(dir.parent_path() / "theme-options.json", nested(6000));
  CHECK_EQ(store.read("sample")->values.at("compact").boolValue, false);
  fs::remove(dir.parent_path() / "theme-options.json");
}

void testFiles(const fs::path& dir)
{
  ThemeStore store(dir, "0.2.0");
  writeFile(dir / "Drop In.css", "/** @name Dropped CSS */ :root { --accent: #112233; }");
  CHECK_EQ(byId(store.list(), "drop-in")->meta.name, "Dropped CSS");
  // A native sheet beside a CSS one takes its place.
  writeFile(dir / "Drop In.rcss", "/** @name Dropped RCSS */ body { --accent: #112233; }");
  CHECK_EQ(store.read("drop-in")->sheets[0].path, "Drop In.rcss");
  CHECK(store.read("drop-in")->sheets[0].native);
  writeFile(dir / "Sample" / "pages.rcss", "body {}");
  CHECK_EQ(store.read("sample")->sheets[1].path, "Sample/pages.rcss");
  fs::remove(dir / "Sample" / "pages.rcss");

  // A file loses to a folder with the same id.
  writeFile(dir / "old-theme.css", "/** @name File loses to folder */");
  CHECK_EQ(store.read("old-theme")->meta.name, "Exact folder wins");

  CHECK(!store.customSheet());
  writeFile(dir / "custom.css", ".card { border-radius: 0; }");
  CHECK(byId(store.list(), "custom") == nullptr);
  CHECK_EQ(store.customSheet()->path, "custom.css");
  writeFile(dir / "custom.rcss", "");
  CHECK_EQ(store.customSheet()->path, "custom.rcss");
  fs::remove(dir / "custom.rcss");
}

void testValues(const fs::path& dir)
{
  ThemeStore store(dir, "0.2.0");
  const ThemeDocument sample = *store.read("sample");
  std::thread other([&] { store.saveValues(sample, {{"compact", true}}); });
  other.join();
  const ThemeValues kept = store.saveValues(sample, {{"compact", false}, {"accent", "#123456"}, {"text-size", 100}, {"injected", "x"}});
  CHECK_EQ(kept.at("text-size").numberValue, 18.0);
  CHECK_EQ(kept.count("injected"), size_t{0});

  ThemeStore reopened(dir, "0.2.0");
  CHECK_EQ(reopened.read("sample")->values.at("accent").stringValue, "#123456");
  CHECK_EQ(reopened.read("sample")->values.at("compact").boolValue, false);
  // Beside settings.json, as the old app has it.
  const json file = json::parse(shardtest::readFile(dir.parent_path() / "theme-options.json"));
  CHECK_EQ(file["sample"]["accent"], json("#123456"));
  store.saveValues(sample, json::object());
  CHECK_EQ(store.read("sample")->values.at("accent").stringValue, "#85dcc4");
}

void testBoundaries(const fs::path& temp, const fs::path& dir)
{
  ThemeStore store(dir, "0.2.0");
  writeFile(temp / "outside" / "private.css", "secret");
  CHECK_THROWS_MSG(store.readAsset("../outside/private.css"), "not a path below");
  CHECK_THROWS(store.readAsset((temp / "outside" / "private.css").string()));
  CHECK_THROWS(store.readAsset("Sample/missing.png"));
  writeFile(dir / "Sample" / "large.css", std::string(2 * 1024 * 1024 + 1, ' '));
  CHECK_THROWS_MSG(store.readText("Sample/large.css"), "2 MB");
  CHECK(!store.readAsset("Sample/large.css").empty());
  fs::remove(dir / "Sample" / "large.css");

  // A link out of the folder. Windows lets normal users make junctions only.
#ifdef _WIN32
  const std::string command = "cmd /c mklink /J \"" + (dir / "escape").string() + "\" \"" + (temp / "outside").string() + "\" >nul";
  const bool linked = std::system(command.c_str()) == 0;
#else
  std::error_code ec;
  fs::create_directory_symlink(temp / "outside", dir / "escape", ec);
  const bool linked = !ec;
#endif
  CHECK(linked);
  CHECK_THROWS_MSG(store.readText("escape/private.css"), "leaves");
  CHECK(byId(store.list(), "escape") == nullptr);
  fs::remove(dir / "escape");
  CHECK(fs::exists(temp / "outside" / "private.css"));
}

void testPaths(const fs::path& temp, const fs::path& dir)
{
  for (const char* good : {"a.css", "My theme/pages/library.css", "a/.hidden/b.c.svg", "\xC3\xA9t\xC3\xA9/\xE6\x98\x9F.png", "console/common.css", "com/nullable.css", "a b/#%?.svg"})
    CHECK(isThemePath(good));
  for (const std::string bad :
       {"", "/", "//server/share/a.css", "/etc/passwd", "\\\\server\\share\\a.css", "\\a.css", "a\\b.css", "a/..\\..\\b.css", "C:/Windows/win.ini", "C:a.css", "a/C:/b.css", "a.css:stream",
        ".", "..", "../a.css", "a/../b.css", "a/./b.css", "a/..", "a//b.css", "a/", "a/.. /b.css", "a/.../b.css", "a./b.css", "a /b.css", "a.css.", "a.css ", "nul", "a/NUL.css", "Con",
        "aux .css", "com1.css", "a/LPT9", "COM\xC2\xB9.css", "conin$", "a\nb.css", "a\xFF.png", "a\xED\xA0\x80.png"})
    CHECK(!isThemePath(bad));
  CHECK(!isThemePath(std::string_view("a\0.css", 6)));

  CHECK_EQ(joinThemePath("A", "./b/../c.png"), "A/c.png");
  CHECK_EQ(joinThemePath("A/b", "../../B/c.png"), "B/c.png");
  CHECK(!isThemePath(joinThemePath("A", "../../../c.png")));
  CHECK(!isThemePath(joinThemePath("A", "//server/c.png")));

  // What is refused is not looked for either: these files are there.
  const ThemeStore store(dir, "0.2.0");
  const auto absolute = (temp / "outside" / "private.css").generic_u8string();
  for (const std::string path : {std::string(absolute.begin(), absolute.end()), std::string("../outside/private.css"), std::string("Sample/../../outside/private.css")}) {
    CHECK(fs::exists(dir / std::u8string(path.begin(), path.end())));
    CHECK(!store.exists(path));
    CHECK_THROWS_MSG(store.readText(path), "not a path below");
    CHECK_THROWS_MSG(store.readAsset(path), "not a path below");
  }
  writeFile(dir / "linked" / "theme.json", "{\"schema\": 1, \"styles\": [\"aux.css\"]}");
  CHECK_THROWS_MSG(store.read("linked"), "not a path below");
  writeFile(dir / "linked" / "theme.json", "{\"schema\": 1, \"styles\": [\"./a.css\"]}");
  writeFile(dir / "linked" / "a.css", "");
  CHECK_EQ(store.read("linked")->sheets[0].path, "linked/a.css");
  fs::create_directories(dir / "linked" / "folder.css");
  CHECK_THROWS_MSG(store.readText("linked/folder.css"), "is not a file");
  fs::remove_all(dir / "linked");
}

void testWatching(const fs::path& dir)
{
  std::mutex mutex;
  std::condition_variable signal;
  int changes = 0;
  auto watcher = TreeWatcher::watch(dir, [&] {
    const std::lock_guard lock(mutex);
    ++changes;
    signal.notify_all();
  });
  CHECK(watcher != nullptr);
  if (!watcher)
    return;
  const auto seen = [&](auto&& change) {
    std::unique_lock lock(mutex);
    const int before = changes;
    lock.unlock();
    change();
    lock.lock();
    return signal.wait_for(lock, std::chrono::seconds(10), [&] { return changes > before; });
  };
  std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the watch starts on its own thread
  CHECK(seen([&] { writeFile(dir / "Sample" / "assets" / "orbit.svg", "updated image"); }));
  CHECK(seen([&] { writeFile(dir / "New folder" / "theme.css", "/** @name New */"); }));
  CHECK(seen([&] { writeFile(dir / "New folder" / "theme.css", "/** @name Newer */"); }));
  CHECK(seen([&] { fs::remove(dir / "New folder" / "theme.css"); }));
  // A burst of writes is one change.
  const int before = changes;
  CHECK(seen([&] {
    for (int i = 0; i < 5; ++i) {
      writeFile(dir / "Drop In.css", std::to_string(i));
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
  }));
  std::this_thread::sleep_for(std::chrono::milliseconds(2 * kThemeReloadDelayMs));
  CHECK_EQ(changes, before + 1);
  watcher.reset();
  CHECK(TreeWatcher::watch(dir / "missing", [] {}) == nullptr);
}

} // namespace

void themetest::testStore()
{
  const shardtest::TempDir temp("shard-themes-");
  const fs::path dir = temp.path / "Themes";
  testDiscovery(dir);
  testNames(dir);
  testHostileFiles(dir);
  testFiles(dir);
  testValues(dir);
  testBoundaries(temp.path, dir);
  testPaths(temp.path, dir);
  testWatching(dir);
}
