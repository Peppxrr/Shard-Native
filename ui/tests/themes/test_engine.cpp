// Switching themes in the running app: options, errors, live reload, files from
// the web and layouts. Includes the switching cases of the old test-themes.
#include "app_tests.h"
#include "fake_transport.h"
#include "theme_tests.h"

#include "app/app.h"
#include "themes/theme_engine.h"

#include <RmlUi/Core/ComputedValues.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace shard::ui;
using namespace uitest;
namespace fs = std::filesystem;

namespace {

using shardtest::writeFile;
using themes::ThemeEngine;

std::string body(Runtime& ui, const char* attribute)
{
  return ui.document()->HasAttribute(attribute) ? ui.document()->GetAttribute<Rml::String>(attribute, "") : "<none>";
}

std::string hex(Rml::Colourb color)
{
  char text[16];
  std::snprintf(text, sizeof(text), "#%02x%02x%02x", color.red, color.green, color.blue);
  return text;
}

std::string background(Runtime& ui, const std::string& selector)
{
  const Rml::Element* e = find(ui, selector);
  return e ? hex(e->GetComputedValues().background_color()) : "<missing>";
}

constexpr const char* kSave = "[data-shard-component=\"capture-button\"]"; // in the accent colour

void testSwitching(Runtime& ui, ThemeEngine& engine, const fs::path& dir)
{
  CHECK_EQ(body(ui, "data-theme"), "default");
  CHECK_EQ(body(ui, "data-shard-theme-api"), "1");
  CHECK_EQ(background(ui, kSave), "#3a6fe8");
  // What the old class names ".capture__title" and ".capture__subject" lead to.
  CHECK_EQ(count(ui, "[data-shard-page=\"capture\"] h1.ellipsis"), 1);
  CHECK_EQ(count(ui, "[data-shard-page=\"capture\"] .session__line"), 1);

  CHECK(engine.show("sample"));
  ui.step(0.02);
  CHECK_EQ(body(ui, "data-theme"), "sample");
  CHECK_EQ(body(ui, "data-theme-compact"), "false");
  CHECK_EQ(body(ui, "data-theme-navigation"), "sidebar");
  CHECK_EQ(body(ui, "data-theme-accent"), "<none>"); // colours are variables only
  CHECK_EQ(background(ui, kSave), "#85dcc4");

  engine.setOptions({{"compact", true}, {"accent", "#123456"}, {"injected", "x"}});
  // Written a moment later, so that dragging a slider does not write each step.
  CHECK(!fs::exists(dir.parent_path() / "theme-options.json"));
  ui.step(0.02);
  CHECK_EQ(body(ui, "data-theme-compact"), "true");
  CHECK_EQ(background(ui, kSave), "#123456");
  CHECK_EQ(engine.variables().at("--theme-accent"), "#123456");
  ui.step(0.5);
  {
    std::ifstream in(dir.parent_path() / "theme-options.json");
    CHECK_EQ(nlohmann::json::parse(in, nullptr, false)["sample"]["accent"], "#123456");
  }

  // A slider that gives a drawing another size with every step does not use up
  // what one theme may have.
  writeFile(dir / "sizes" / "theme.json", R"({"schema": 1, "settings": {"size": {"type": "range", "name": "Size", "default": 10, "min": 1, "max": 500, "step": 1, "unit": "px"}}})");
  writeFile(dir / "sizes" / "a.svg", "<svg xmlns='http://www.w3.org/2000/svg' width='8' height='8'/>");
  writeFile(dir / "sizes" / "theme.css", ".btn { background: url(a.svg) 0 0 / var(--theme-size) auto no-repeat }");
  CHECK(engine.show("sizes"));
  for (int size = 1; size <= 200; ++size) {
    engine.setOptions({{"size", size}});
    CHECK(engine.notes().empty());
  }

  // Nothing of the old theme stays, and it remembers its options.
  CHECK(engine.show("midnight"));
  ui.step(0.02);
  CHECK_EQ(body(ui, "data-theme-compact"), "<none>");
  CHECK_EQ(background(ui, kSave), "#4f8cff");
  CHECK(engine.show("sample"));
  ui.step(0.02);
  CHECK_EQ(body(ui, "data-theme-compact"), "true");
  engine.setOptions(nlohmann::json::object());
  ui.step(0.02);
  CHECK_EQ(body(ui, "data-theme-compact"), "false");

  // Options changed just before another theme is chosen are kept too.
  engine.setOptions(nlohmann::json::object({{"text-size", 17}}));
  CHECK(engine.show("oled"));
  CHECK(engine.show("sample"));
  CHECK_EQ(engine.variables().at("--theme-text-size"), "17dp");
  engine.setOptions(nlohmann::json::object());
}

// A custom.css nobody can use costs itself, not the theme, and above all not the
// start of the app.
void testCustomSheet(Runtime& ui, ThemeEngine& engine, const fs::path& dir)
{
  const fs::path sheet = dir / "custom.css";
  const auto check = [&](const std::string& what, const char* reason) {
    CHECK(engine.show("sample"));
    ui.step(0.02);
    CHECK_EQ(engine.active().meta.id, "sample");
    CHECK_EQ(background(ui, kSave), "#85dcc4");
    CHECK(engine.error().starts_with("Your custom.css was left out: "));
    CHECK_EQ(what + (engine.error().find(reason) != std::string::npos ? "" : ": " + engine.error()), what);
    CHECK(!engine.notes().empty() && engine.notes().back().file == "custom.css");
    // As when the app starts, also without a theme to fall back to.
    for (const char* theme : {"default", "broken", "sample"}) {
      themes::ThemeEngineOptions options;
      options.themesDir = dir;
      options.appVersion = "0.2.0";
      ThemeEngine starting(ui, std::move(options));
      CHECK_EQ(starting.show(theme, true), std::string(theme) != "broken");
      CHECK_EQ(starting.active().meta.id, std::string(theme) == "broken" ? "default" : theme);
      CHECK(!starting.error().empty());
    }
  };
  writeFile(sheet, ":root { --accent: #010203 } /*" + std::string(2 * 1024 * 1024, ' ') + "*/");
  check("too large", "2 MB");
  fs::remove(sheet);
  fs::create_directories(sheet);
  check("a folder", "not a file");
  fs::remove(sheet);
  fs::create_directories(dir.parent_path() / "outside");
  writeFile(dir.parent_path() / "outside" / "a.css", "");
#ifdef _WIN32
  writeFile(sheet, ":root { --accent: #010203 }");
  const HANDLE lock = CreateFileW(sheet.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  check("locked by another program", "Cannot read");
  CloseHandle(lock);
  fs::remove(sheet);
  const std::string command = "cmd /c mklink /J \"" + sheet.string() + "\" \"" + (dir.parent_path() / "outside").string() + "\" >nul";
  CHECK(std::system(command.c_str()) == 0);
#else
  fs::create_symlink(dir.parent_path() / "outside" / "a.css", sheet);
#endif
  check("a link out of the folder", "leaves its folder");
  fs::remove(sheet);
  // Not even an address that is no text stops the rest of the sheet.
  writeFile(sheet, ":root { --accent: #010203 } body { background: url(\"a%FF.png\") }");
  CHECK(engine.show("sample"));
  ui.step(0.02);
  CHECK_EQ(engine.error(), "");
  CHECK_EQ(background(ui, kSave), "#010203");
  fs::remove(sheet);
  CHECK(engine.show("oled"));
  CHECK_EQ(engine.error(), "");
}

// What the app did not survive is not tried again by itself, and only then.
void testCrashes(Runtime& ui, const fs::path& folder)
{
  const fs::path dir = folder / "Crashing";
  const fs::path trial = dir / "cache" / "trying";
  writeFile(dir / "Themes" / "bad" / "theme.json", "{\"schema\": 1, \"name\": \"Bad one\"}");
  writeFile(dir / "Themes" / "bad" / "theme.css", ":root { --accent: #010203 }");
  writeFile(dir / "Themes" / "good" / "theme.css", ":root { --accent: #040506 }");
  std::string saved = "nothing";
  const auto start = [&] {
    themes::ThemeEngineOptions options;
    options.themesDir = dir / "Themes";
    options.cacheDir = dir / "cache";
    options.appVersion = "0.2.0";
    options.save = [&](const std::string& id) { saved = id; };
    return std::make_unique<ThemeEngine>(ui, std::move(options));
  };
  const auto wasTrying = [&] {
    std::ifstream in(trial, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
  };
  const auto frames = [&](int count) {
    for (int i = 0; i < count; ++i)
      ui.step(0.02);
  };

  auto engine = start();
  CHECK(engine->show("bad", true));
  CHECK_EQ(wasTrying(), ""); // no window yet, and perhaps not for hours
  frames(1);
  CHECK_EQ(wasTrying(), "bad\n");
  fs::copy_file(trial, dir / "crashed");
  frames(5);
  CHECK(!fs::exists(trial));
  CHECK(engine->show("bad"));
  frames(1);
  CHECK(fs::exists(trial));
  engine.reset(); // closed in time
  CHECK(!fs::exists(trial));

  const auto afterCrash = [&](const std::string& what, const std::string& id) {
    writeFile(trial, what);
    engine = start();
    CHECK(!fs::exists(trial)); // so the start after this one is an ordinary one
    return engine->show(id, true);
  };
  CHECK(!afterCrash(shardtest::readFile(dir / "crashed"), "bad"));
  frames(2);
  CHECK_EQ(engine->active().meta.id, "default");
  CHECK_EQ(background(ui, kSave), "#3a6fe8");
  CHECK_EQ(engine->error(), "Shard closed unexpectedly while it showed the theme \"Bad one\". Default is shown until you select \"Reload themes\" in Settings.");
  CHECK_EQ(saved, "nothing");
  // A change in the folder does not bring it back, the user does.
  bool told = false;
  const auto listening = engine->changed.subscribe([&] { told = true; });
  writeFile(dir / "Themes" / "good" / "theme.css", ":root { --accent: #040507 }");
  CHECK(waitFor(ui, [&] { return told; }));
  CHECK_EQ(engine->active().meta.id, "default");
  engine->reload();
  CHECK_EQ(engine->active().meta.id, "bad");
  CHECK_EQ(engine->error(), "");
  frames(5);
  CHECK(!fs::exists(trial));

  // It ended while another theme was tried: the saved one still works.
  CHECK(afterCrash("bad\n", "good"));
  CHECK_EQ(engine->active().meta.id, "good");
  CHECK_EQ(engine->error(), "Shard closed unexpectedly while it showed the theme \"Bad one\".");
  CHECK(engine->show("bad"));
  CHECK_EQ(engine->error(), "");

  // A choice that does not work yet is kept once it does, if nothing else was
  // chosen in between.
  writeFile(dir / "Themes" / "late" / "theme.css", "");
  writeFile(dir / "Themes" / "late" / "theme.json", "{");
  CHECK(!engine->select("late"));
  CHECK_EQ(saved, "nothing");
  writeFile(dir / "Themes" / "late" / "theme.json", "{\"schema\": 1}");
  engine->reload();
  CHECK_EQ(saved, "late");
  writeFile(dir / "Themes" / "late" / "theme.json", "{");
  CHECK(!engine->select("late"));
  saved = "nothing";
  CHECK(engine->show("good"));
  writeFile(dir / "Themes" / "late" / "theme.json", "{\"schema\": 1}");
  engine->reload();
  CHECK_EQ(saved, "nothing");

  // The user's own sheet is used with every theme.
  writeFile(dir / "Themes" / "custom.css", ":root { --accent: #070809 }");
  engine = start();
  CHECK(engine->show("default", true));
  frames(1);
  CHECK_EQ(wasTrying(), "default\ncustom.css\n");
  engine.reset();
  CHECK(!afterCrash("gone\ncustom.css\n", "default"));
  frames(2);
  CHECK_EQ(background(ui, kSave), "#3a6fe8");
  CHECK_EQ(engine->error(), "Shard closed unexpectedly while it showed the theme \"gone\" with your custom.css. Default is shown without custom.css until you select \"Reload themes\" in Settings.");
  CHECK(engine->show("default"));
  frames(2);
  CHECK_EQ(background(ui, kSave), "#070809");
}

void testErrors(Runtime& ui, ThemeEngine& engine, const fs::path& dir)
{
  writeFile(dir / "broken" / "theme.json", "{unfinished");
  writeFile(dir / "broken" / "theme.css", "");
  CHECK(engine.show("midnight"));
  CHECK(!engine.show("broken"));
  ui.step(0.02);
  CHECK_EQ(engine.active().meta.id, "midnight");
  CHECK_EQ(body(ui, "data-theme"), "midnight");
  CHECK_EQ(engine.error(), "theme.json is not valid JSON, see line 1.");
  CHECK(!engine.show("gone"));
  CHECK_EQ(engine.error(), "The theme \"gone\" is no longer installed.");
  // It is shown as soon as its author has repaired it.
  CHECK(!engine.show("broken"));
  writeFile(dir / "broken" / "theme.json", "{\"schema\": 1}");
  CHECK(waitFor(ui, [&] { return engine.active().meta.id == "broken"; }));
  CHECK_EQ(engine.error(), "");
  writeFile(dir / "broken" / "theme.json", "{unfinished");
  CHECK(waitFor(ui, [&] { return !engine.error().empty(); }));
  // When the app starts there is nothing to stay with.
  CHECK(!engine.show("broken", true));
  ui.step(0.02);
  CHECK_EQ(body(ui, "data-theme"), "default");
  CHECK(!engine.error().empty());
  CHECK(engine.show("midnight"));
  CHECK_EQ(engine.error(), "");

  // custom.css comes after every theme, also the built-in ones.
  writeFile(dir / "custom.css", ":root { --accent: #010203 }");
  CHECK(engine.show("sample"));
  ui.step(0.02);
  CHECK_EQ(background(ui, kSave), "#010203");
  CHECK(engine.show("oled"));
  ui.step(0.02);
  CHECK_EQ(background(ui, kSave), "#010203");
  fs::remove(dir / "custom.css");

  testCustomSheet(ui, engine, dir);

  const auto& list = engine.list();
  CHECK(list.size() >= 5);
  CHECK_EQ(list[0].meta.id, "default");
  CHECK_EQ(list[1].meta.name, "OLED");
  CHECK_EQ(list[2].meta.id, "midnight");
  for (const auto& entry : list) {
    if (entry.meta.id == "broken")
      CHECK(entry.meta.error.has_value());
    if (entry.meta.id == "sample")
      CHECK_EQ(entry.variables.at("--accent"), "#85dcc4"); // for its miniature
  }
}

void testReloading(Runtime& ui, ThemeEngine& engine, const fs::path& dir)
{
  const fs::path sheet = dir / "live" / "theme.css";
  writeFile(sheet, ":root { --accent: #111111 }");
  CHECK(engine.show("live"));
  ui.step(0.02);
  CHECK_EQ(background(ui, kSave), "#111111");
  writeFile(sheet, ":root { --accent: #222222 }");
  CHECK(waitFor(ui, [&] { return background(ui, kSave) == "#222222"; }));

  // An author who saves something broken keeps seeing the last good version.
  writeFile(dir / "live" / "theme.json", "{\"schema\": 1, ");
  CHECK(waitFor(ui, [&] { return !engine.error().empty(); }));
  CHECK_EQ(background(ui, kSave), "#222222");
  writeFile(dir / "live" / "theme.json", "{\"schema\": 1, \"name\": \"Live\"}");
  CHECK(waitFor(ui, [&] { return engine.error().empty() && engine.active().meta.name == "Live"; }));

  // New themes appear in the list.
  writeFile(dir / "Dropped.css", "/** @name Dropped */");
  CHECK(waitFor(ui, [&] { return std::any_of(engine.list().begin(), engine.list().end(), [](const auto& e) { return e.meta.name == "Dropped"; }); }));

  // A theme that is deleted while it is shown stays until another is chosen.
  fs::remove_all(dir / "live");
  CHECK(waitFor(ui, [&] { return !engine.error().empty(); }));
  CHECK_EQ(background(ui, kSave), "#222222");
}

// The app and a theme may both set a border or a padding with variables. RmlUi
// would apply such shorthands in any order, so the theme's are taken apart.
void testShorthands(Runtime& ui, ThemeEngine& engine, const fs::path& dir)
{
  std::string gallery;
  ui.files().read("rcss/gallery.rcss", gallery);
  CHECK(gallery.find(".g-circle { border-radius: 32dp; border: 2dp var(--accent); }") != std::string::npos);
  writeFile(dir / "sides" / "theme.css", ":root { --line: #010203; --space: 3px }\n.g-circle { border-color: var(--line) }\n.g-border { border: 4px solid var(--line) }\n"
                                         ".g-card { padding: var(--space) }\n");
  writeFile(dir / "sides-native" / "theme.rcss", "body { --line: #010203; --space: 3px; }\n.g-circle { border-top-color: var(--line); border-left-color: var(--line); }\n"
                                                 ".g-border { border-top-width: 4px; border-top-color: var(--line); border-left-color: var(--line); }\n"
                                                 ".g-card { padding-top: var(--space); padding-left: var(--space); }\n");
  ui.router().go("gallery");
  for (const char* theme : {"sides", "sides-native"}) {
    CHECK(engine.show(theme));
    ui.step(0.02);
    CHECK_EQ(engine.notes().size(), size_t{0});
    for (const char* selector : {".g-circle", ".g-border"}) {
      const auto& computed = find(ui, selector)->GetComputedValues();
      CHECK_EQ(hex(computed.border_top_color()), "#010203");
      CHECK_EQ(hex(computed.border_left_color()), "#010203");
    }
    CHECK_EQ(find(ui, ".g-circle")->GetComputedValues().border_top_width(), 2.f);
    CHECK_EQ(find(ui, ".g-border")->GetComputedValues().border_top_width(), 4.f);
    CHECK_EQ(find(ui, ".g-card")->GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Top), 3.f);
    CHECK_EQ(find(ui, ".g-card")->GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Left), 3.f);
  }
  ui.router().go("capture");
  ui.step(0.02);
}

void testSettings(Runtime& ui, ThemeEngine& engine)
{
  auto& settings = app::services().settings();
  CHECK(engine.select("midnight"));
  ui.step(0.02);
  CHECK_EQ(settings.get().appearance.theme, "midnight");
  // Trying a theme does not change the settings.
  CHECK(engine.show("oled"));
  ui.step(0.02);
  CHECK_EQ(settings.get().appearance.theme, "midnight");
  // Changed by someone else, for example by "Discard changes".
  auto changed = settings.get();
  changed.appearance.theme = "default";
  settings.save(changed);
  CHECK(waitFor(ui, [&] { return engine.active().meta.id == "default"; }));
}

void testRemote(Runtime& ui, const fs::path& folder)
{
  // One pixel.
  const std::string png("\211\120\116\107\015\012\032\012\000\000\000\015\111\110\104\122\000\000\000\001\000\000\000\001\010\006\000\000\000\037\025\304\211\000\000\000\015\111\104\101\124\170\234\143\370\337\300\360\037\000\006\200\002\177\020\114\033\341\000\000\000\000\111\105\116\104\256\102\140\202", 70);
  writeFile(folder / "Themes" / "web" / "theme.css",
            "@import url(\"https://example.com/more.css\"); @import \"https://example.com/none.css\"; body { background: url(https://example.com/a.png) }");
  themetest::FakeTransport::Server server;
  server.pages["https://example.com/more.css"] = {200, "", ":root { --accent: #abcdef } .card { background: url(/sub/b.png) }"};
  server.pages["https://example.com/a.png"] = {200, "", png};
  server.pages["https://example.com/sub/b.png"] = {200, "", png};

  themes::ThemeEngineOptions options;
  options.themesDir = folder / "Themes";
  options.cacheDir = folder / "cache";
  options.appVersion = "0.2.0";
  options.transport = std::make_unique<themetest::FakeTransport>(server);
  const auto notesAbout = [](const ThemeEngine& engine, const char* text) {
    return std::count_if(engine.notes().begin(), engine.notes().end(), [&](const auto& note) { return note.reason.find(text) != std::string::npos; });
  };
  {
    ThemeEngine engine(ui, std::move(options));
    // Shown at once, the files follow. One sheet leads to another picture.
    CHECK(engine.show("web"));
    CHECK(engine.loading());
    CHECK(notesAbout(engine, "not been downloaded yet") >= 2);
    // The folder was written just before, so the engine may start over once.
    CHECK(waitFor(ui, [&] {
      return !engine.loading() && background(ui, kSave) == "#abcdef" && notesAbout(engine, "not been downloaded yet") == 0 && notesAbout(engine, "(404)") == 1;
    }));
    {
      const std::lock_guard lock(server.mutex);
      // Only what failed may be asked for again, if the folder was just read anew.
      CHECK_EQ(std::set<std::string>(server.requests.begin(), server.requests.end()).size(), size_t{4});
      CHECK_EQ(std::count(server.requests.begin(), server.requests.end(), "https://example.com/a.png"), 1);
      server.requests.clear();
    }
    // Nothing is asked for twice, and nothing at all while it is not shown.
    CHECK(engine.show("default"));
    CHECK(!engine.loading());
  }
  options = {};
  options.themesDir = folder / "Themes";
  options.cacheDir = folder / "cache";
  {
    // Without the web the copies on disk are not used either: no loader, no files.
    ThemeEngine engine(ui, std::move(options));
    CHECK(engine.show("web"));
    ui.step(0.02);
    CHECK_EQ(background(ui, kSave), "#3a6fe8");
    CHECK(engine.show("default"));
  }
  CHECK_EQ(server.requests.size(), size_t{0});
  CHECK(!fs::exists(folder / "cache" / "stage" / "1"));
}

// 64 MB from the web are for the whole theme, also when a file leads to others.
void testRemoteBudget(Runtime& ui, const fs::path& folder)
{
  themetest::FakeTransport::Server server;
  std::string here = "@import url(\"https://example.com/more.css\");", there;
  for (int i = 0; i < 8; ++i) {
    const std::string url = "https://example.com/" + std::to_string(i) + ".png";
    (i < 4 ? here : there) += ".card:nth-child(" + std::to_string(i + 1) + ") { background: url(" + url + ") }";
    server.pages[url] = {200, "", "\211PNG\r\n\032\n" + std::string(9'000'000, 'x')};
  }
  server.pages["https://example.com/more.css"] = {200, "", there};
  writeFile(folder / "Themes" / "large" / "theme.css", here);

  themes::ThemeEngineOptions options;
  options.themesDir = folder / "Themes";
  options.cacheDir = folder / "large";
  options.appVersion = "0.2.0";
  options.transport = std::make_unique<themetest::FakeTransport>(server);
  ThemeEngine engine(ui, std::move(options));
  CHECK(engine.show("large"));
  const auto tooMuch = [&] {
    return std::count_if(engine.notes().begin(), engine.notes().end(), [](const auto& note) { return note.reason.find("too much from the web") != std::string::npos; });
  };
  const auto finished = [&] { return waitFor(ui, [&] { return !engine.loading() && tooMuch() > 0; }); };
  const bool told = finished() || finished() || finished(); // writing 64 MB takes its time on a busy PC
  CHECK(told);
  if (!told) {
    std::printf("loading: %d, %zu requests, error: %s\n", engine.loading(), server.requests.size(), engine.error().c_str());
    for (const auto& note : engine.notes())
      std::printf("  %s: %s\n", note.value.c_str(), note.reason.c_str());
  }
  CHECK_EQ(tooMuch(), 1); // 7 x 9 MB fit
  CHECK(engine.show("default"));
}

// The list only needs the colours of each theme, and opening Settings must not
// wait for themes nobody chose.
void testListing(Runtime& ui, const fs::path& folder)
{
  std::string endless = ":root { --accent: #123456; --v0: var(--none,); ";
  for (int i = 1; i < 23; ++i) {
    endless += "--v" + std::to_string(i) + ": ";
    for (int n = 0; n < 10; ++n)
      endless += "var(--v" + std::to_string(i - 1) + ") ";
    endless += "; ";
  }
  for (int i = 0; i < 25; ++i)
    writeFile(folder / "Themes" / ("endless " + std::to_string(i)) / "theme.css", endless + "}");
  for (int i = 0; i < 25; ++i)
    fs::copy(fs::path(SHARD_SOURCE_DIR) / "ui/tests/themes/fixtures/sample", folder / "Themes" / ("glow " + std::to_string(i)), fs::copy_options::recursive);
  themes::ThemeEngineOptions options;
  options.themesDir = folder / "Themes";
  options.appVersion = "0.2.0";
  ThemeEngine engine(ui, std::move(options));
  const double start = themetest::cpuSeconds();
  const auto& list = engine.list();
  CHECK(themetest::cpuSeconds() - start < 8);
  CHECK_EQ(list.size(), size_t{53});
  for (const auto& entry : list)
    CHECK(!entry.meta.error);

  // With a custom.css like that the theme is shown without it.
  writeFile(folder / "Themes" / "custom.css", endless + "}");
  CHECK(engine.show("glow-1"));
  CHECK(engine.error().find("custom.css was left out: Together with this theme it takes too long") != std::string::npos);
  CHECK_EQ(engine.variables().at("--accent"), "#85dcc4");
  CHECK(engine.show("default"));
}

// RmlUi gets only as much of a huge theme as it can read in a moment, or the app
// would stand still and keep the user from choosing another one.
void testLargeThemes(Runtime& ui, ThemeEngine& engine, const fs::path& dir)
{
  std::string rules, wide, text;
  for (int i = 0; i < 19'000; ++i) {
    const std::string n = std::to_string(i);
    rules += ".a" + n + ":hover .b{color:#" + std::to_string(100000 + i) + "}";
    wide += "[a" + n + "] *{color:#" + std::to_string(100000 + i) + "}";
  }
  for (int i = 0; i < 110; ++i) {
    text += ".a" + std::to_string(i) + "{background:linear-gradient(red";
    for (int s = 0; s < 4500; ++s)
      text += ",red";
    text += ")}";
  }
  // Native sheets go to RmlUi as they are.
  writeFile(dir / "native" / "theme.rcss", wide);
  const std::vector<std::pair<const char*, std::string>> sheets = {{"rules", rules}, {"wide", wide}, {"text", text}, {"native", ""}};
  for (const auto& [name, css] : sheets) {
    writeFile(dir / name / "theme.css", css);
    const double start = themetest::cpuSeconds();
    CHECK(engine.show(name));
    ui.step(0.02);
    ui.step(0.02);
    CHECK(themetest::cpuSeconds() - start < 8); // about 1 as a rule
    CHECK(!engine.notes().empty() && engine.notes().back().reason.find("rest of the theme was left out") != std::string::npos);
    fs::remove_all(dir / name);
  }
  CHECK(engine.show("default"));
}

void testLayouts(Runtime& ui, ThemeEngine& engine, const fs::path& dir)
{
  writeFile(dir / "frame" / "theme.rcss", "body { --accent: #333333; }\n.hello { height: 40dp; color: #ff0000; }\n");
  writeFile(dir / "frame" / "layout.rml",
            "<layout><part name=\"navigation\"/><div class=\"hello\"><shard-icon name=\"film\"/> Hello</div><part name=\"content\"/><part name=\"window-controls\"/></layout>");
  CHECK(engine.show("frame"));
  CHECK(waitFor(ui, [&] { return count(ui, ".hello") == 1; }));
  CHECK_EQ(engine.notes().size(), size_t{0});
  CHECK_EQ(count(ui, "[data-shard-slot=\"statusbar\"]"), 0);
  CHECK_EQ(count(ui, "[data-shard-page=\"capture\"]"), 1);
  CHECK_EQ(background(ui, kSave), "#333333");
  // The rest still works.
  click(ui, "[data-shard-nav=\"games\"]");
  CHECK_EQ(ui.router().current(), "games");
  ui.router().go("capture");
  ui.step(0.02);

  // A mistake in it costs the layout, not the theme.
  writeFile(dir / "frame" / "layout.rml", "<layout><script>x</script></layout>");
  CHECK(waitFor(ui, [&] { return count(ui, ".hello") == 0; }));
  CHECK_EQ(engine.active().meta.id, "frame");
  CHECK_EQ(engine.notes().size(), size_t{1});
  CHECK_EQ(count(ui, "[data-shard-slot=\"statusbar\"]"), 1);
  CHECK_EQ(background(ui, kSave), "#333333");
}

} // namespace

void themetest::testEngine(Runtime& ui, const fs::path& userData)
{
  const fs::path dir = userData / "Themes";
  ThemeEngine& engine = app::themes();
  CHECK_EQ(engine.folder(), [&] { const auto text = dir.u8string(); return std::string(text.begin(), text.end()); }());
  testSwitching(ui, engine, dir);
  testErrors(ui, engine, dir);
  testReloading(ui, engine, dir);
  testShorthands(ui, engine, dir);
  testSettings(ui, engine);
  testLargeThemes(ui, engine, dir);
  testListing(ui, userData / "many");
  testLayouts(ui, engine, dir);
  CHECK(engine.show("default"));
  ui.step(0.02);
  testRemote(ui, userData / "remote");
  testRemoteBudget(ui, userData / "remote");
  testCrashes(ui, userData);
  CHECK(engine.show("default"));
  ui.step(0.02);
}
