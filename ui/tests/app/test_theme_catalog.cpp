// The theme engine as the Settings page sees it, with a theme on disk.
#include "page_test.h"

#include "app/theme_catalog.h"
#include "services/text.h"
#include "themes/theme_engine.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

using namespace pagetest;
using app::settings::ThemeEntry;
using shard::themes::ThemeValue;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& file, const std::string& text)
{
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << text;
}

const ThemeEntry* entry(const app::settings::ThemeCatalog& catalog, const std::string& id)
{
  for (const ThemeEntry& theme : catalog.themes())
    if (theme.meta.id == id)
      return &theme;
  return nullptr;
}

// Runs `call` with a callback and returns what it was told: "" for success.
template <class Call> std::string told(Runtime& ui, Call call)
{
  std::string answer = "(no answer)";
  call([&](const services::Status& status) { answer = status ? "" : status.error(); });
  CHECK_EQ(answer, std::string("(no answer)")); // never at once
  ui.step(0.02);
  return answer;
}

void testCatalog()
{
  const shardtest::TempDir data;
  const fs::path themes = data.path / "Themes";
  write(themes / "Glow" / "theme.json", R"({"schema": 1, "name": "Glow", "author": "Mika", "styles": ["theme.css"], "settings": {
    "accent": {"type": "color", "name": "Accent", "default": "#85dcc4"},
    "round": {"type": "range", "name": "Corners", "default": 8, "min": 0, "max": 16, "step": 1, "unit": "px"},
    "dense": {"type": "boolean", "name": "Compact rows", "default": false}}})");
  write(themes / "Glow" / "theme.css", ":root { --bg-0: #101418; color-scheme: dark; }\n"
                                       "[data-shard-component=\"card\"] {\n  border-style: dashed;\n  mix-blend-mode: screen;\n}\n");
  write(themes / "Broken" / "theme.json", "{ not json");

  RuntimeOptions options;
  options.offscreen = options.software = true;
  options.assets = SHARD_TEST_ASSETS;
  options.userData = services::fromPath(data.path);
  options.fixture = {{"scenario", "idle"}};
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return;
  registerWidgets(*ui);
  registerApp(*ui);
  ui->step(0.02);
  {
    const auto catalog = app::themeCatalog(app::themes());
    int changes = 0;
    const auto subscription = catalog->changed.subscribe([&] { ++changes; });
    CHECK_EQ(fs::path(services::toPath(catalog->folder())), themes);
    CHECK(catalog->themes().size() == 5 && catalog->themes()[0].meta.id == "default");
    const ThemeEntry* broken = entry(*catalog, "broken");
    CHECK(broken && broken->meta.error && !broken->meta.error->empty());
    const ThemeEntry* glow = entry(*catalog, "glow");
    CHECK(glow && glow->options.empty() && glow->drops.empty()); // not in use
    CHECK(glow && glow->tokens.count("--bg-0") && glow->tokens.at("--bg-0") == "#101418");

    // The page saves the choice, the engine follows the settings.
    auto settings = app::services().settings().get();
    settings.appearance.theme = "glow";
    app::services().settings().save(settings);
    ui->step(0.02);
    CHECK_EQ(app::themes().active().meta.id, std::string("glow"));
    CHECK(changes > 0);
    glow = entry(*catalog, "glow");
    CHECK(glow && glow->options.size() == 3 && glow->options[0].first == "accent" && glow->values.at("accent").stringValue == "#85dcc4");
    // What is lost is listed with its place; what only matters to browsers is not.
    CHECK(glow && std::any_of(glow->drops.begin(), glow->drops.end(), [](const auto& drop) {
      return drop.what.starts_with("mix-blend-mode: screen in ") && drop.where == "Glow/theme.css:4" && !drop.why.empty();
    }));
    CHECK(glow && std::none_of(glow->drops.begin(), glow->drops.end(), [](const auto& drop) { return drop.what.find("color-scheme") != std::string::npos; }));

    const auto set = [&](const std::string& id, const std::string& key, ThemeValue value) {
      return told(*ui, [&](auto done) { catalog->setOption(id, key, std::move(value), std::move(done)); });
    };
    CHECK_EQ(set("glow", "accent", ThemeValue::str("#ff0000")), std::string());
    CHECK_EQ(set("glow", "dense", ThemeValue::boolean(true)), std::string());
    CHECK_EQ(set("glow", "round", ThemeValue::num(99)), std::string());
    const auto& values = entry(*catalog, "glow")->values;
    CHECK(values.at("accent").stringValue == "#ff0000" && values.at("dense").boolValue && values.at("round").numberValue == 16);
    // Refused, and nothing changes.
    CHECK(!set("glow", "accent", ThemeValue::str("red; } body { display: none")).empty());
    CHECK(!set("glow", "dense", ThemeValue::str("yes")).empty());
    CHECK(!set("glow", "missing", ThemeValue::num(1)).empty());
    CHECK(!set("oled", "accent", ThemeValue::str("#00ff00")).empty());
    CHECK_EQ(entry(*catalog, "glow")->values.at("accent").stringValue, std::string("#ff0000"));
    CHECK_EQ(told(*ui, [&](auto done) { catalog->resetOptions("glow", std::move(done)); }), std::string());
    CHECK_EQ(entry(*catalog, "glow")->values.at("accent").stringValue, std::string("#85dcc4"));

    // A theme that breaks keeps its last look and says why.
    write(themes / "Glow" / "theme.json", "{");
    CHECK(!told(*ui, [&](auto done) { catalog->reload(std::move(done)); }).empty());
    CHECK_EQ(app::themes().active().meta.id, std::string("glow"));
    CHECK(entry(*catalog, "glow")->meta.error.has_value());
  }
  releaseApp();
}

// Default instead of the chosen theme.
class Refused final : public app::settings::ThemeCatalog {
public:
  explicit Refused(int& reloads) : themes_(1), reloads_(reloads) { themes_[0].meta.id = themes_[0].meta.name = "default"; }
  const std::vector<ThemeEntry>& themes() const override { return themes_; }
  std::string folder() const override { return {}; }
  bool shown(const std::string&) const override { return false; }
  void reload(services::StatusCallback) override { ++reloads_; }
  void setOption(const std::string&, const std::string&, ThemeValue, services::StatusCallback) override {}
  void resetOptions(const std::string&, services::StatusCallback) override {}

private:
  std::vector<ThemeEntry> themes_;
  int& reloads_;
};

// The app says at the start which theme it did not survive, and a click on that
// theme tries it again.
void testAfterCrash()
{
  const shardtest::TempDir data;
  write(data.path / "Themes" / "glow" / "theme.css", "/** @name Glow */ :root { --bg-0: #101418; }");
  write(data.path / "theme-cache" / "trying", "glow\n");
  RuntimeOptions options;
  options.offscreen = options.software = true;
  options.assets = SHARD_TEST_ASSETS;
  options.userData = services::fromPath(data.path);
  options.theme = "glow";
  options.fixture = {{"scenario", "idle"}};
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return;
  registerWidgets(*ui);
  registerApp(*ui);
  ui->step(0.1);
  CHECK_EQ(app::themes().active().meta.id, std::string("default"));
  const Rml::Element* message = uitest::find(*ui, ".toast");
  CHECK(message && dom::textOf(message).find("while it showed the theme \"Glow\"") != std::string::npos);

  int reloads = 0;
  app::settings::provide(std::make_unique<Refused>(reloads));
  ui->router().go("settings");
  ui->step(0.1);
  click(*ui, "[data-theme-id=\"default\"]");
  ui->step(0.05);
  CHECK_EQ(reloads, 1);
  releaseApp();
}

} // namespace

int main()
{
  testCatalog();
  testAfterCrash();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
