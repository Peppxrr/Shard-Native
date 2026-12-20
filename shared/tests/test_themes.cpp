#include "test_util.h"

#include "shard/themes/theme_validation.h"

#include <filesystem>
#include <fstream>

using namespace shard::themes;

namespace shardtest {

void runThemeTests()
{
  const std::filesystem::path examplePath =
      std::filesystem::path(SHARD_REPO_ROOT) / "ui/tests/themes/fixtures/sample/theme.json";
  const nlohmann::json example = nlohmann::json::parse(readFile(examplePath));

  // Manifest validation (ported from app/scripts/test-themes.mjs).
  const ThemeManifest manifest = parseThemeManifest(example, "0.1.5");
  CHECK_EQ(manifest.schema, 1);
  CHECK_EQ(manifest.name.value_or(""), std::string("Sample"));
  CHECK_EQ(manifest.styles.size(), size_t(2));
  CHECK_EQ(manifest.settings.size(), size_t(6));
  CHECK_THROWS_MSG(parseThemeManifest(example, "0.1.4"), "Requires Shard");
  CHECK_THROWS_MSG((parseThemeManifest(nlohmann::json{{"schema", 2}}, "0.1.5")), "Unsupported");
  CHECK_THROWS_MSG((parseThemeManifest(nlohmann::json{{"schema", 1}, {"name", ""}}, "0.1.5")), "Invalid name");
  CHECK_THROWS_MSG((parseThemeManifest(nlohmann::json{{"schema", 1}, {"minShardVersion", "0.1"}}, "0.1.5")), "minShardVersion");
  for (const std::string& huge : {std::string("99999999999.0.0"), std::string(400, '9') + ".0.0"})
    CHECK_THROWS_MSG((parseThemeManifest(nlohmann::json{{"schema", 1}, {"minShardVersion", huge}}, "0.1.5")), ("Requires Shard " + huge + " or newer.").c_str());
  CHECK_EQ(parseThemeManifest(nlohmann::json{{"schema", 1}, {"minShardVersion", "0.1.5"}}, "0.1.10").schema, 1);
  for (const char* bad : {"../outside.css", "/outside.css", "C:\\outside.css", "https://example.org/theme.css",
                          "foo.js", "foo.css?x"}) {
    CHECK_THROWS_MSG((parseThemeManifest(nlohmann::json{{"schema", 1}, {"styles", nlohmann::json::array({bad})}}, "0.1.5")),
                     "Invalid");
  }
  CHECK_THROWS_MSG((parseThemeManifest(nlohmann::json{{"schema", 1}, {"styles", nlohmann::json::array()}}, "0.1.5")),
                   "styles must contain");
  CHECK_THROWS_MSG((parseThemeManifest(nlohmann::json::array(), "0.1.5")), "Expected an object");
  CHECK_EQ(parseThemeManifest(example, "0.2.0").styles.size(), size_t(2));
  CHECK_THROWS_MSG(
      (parseThemeManifest(nlohmann::json{{"schema", 1},
                                         {"settings", {{"accent", {{"type", "color"},
                                                                   {"name", "Accent"},
                                                                   {"default", "red; } body { display:none"}}}}}},
                          "0.1.5")),
      "hex");
  CHECK_THROWS_MSG(
      (parseThemeManifest(nlohmann::json{{"schema", 1},
                                         {"settings", {{"size", {{"type", "range"}, {"name", "Size"}, {"min", 2}, {"max", 1}, {"default", 1}}}}}},
                          "0.1.5")),
      "range");
  CHECK_THROWS_MSG(
      (parseThemeManifest(nlohmann::json{{"schema", 1}, {"settings", {{"BadKey", {{"type", "boolean"}, {"name", "B"}, {"default", true}}}}}},
                          "0.1.5")),
      "Invalid option key");
  CHECK_THROWS_MSG(
      (parseThemeManifest(nlohmann::json{{"schema", 1}, {"settings", {{"mode", {{"type", "text"}, {"name", "M"}, {"default", "x"}}}}}},
                          "0.1.5")),
      "unsupported option type");

  // Option value normalization + CSS emission.
  const nlohmann::json input = {{"accent", "url(https://bad)"},
                                {"text-size", 100},
                                {"navigation", "invalid"},
                                {"compact", true},
                                {"injected", "bad"}};
  const ThemeValues values = normalizeThemeValues(manifest.settings, input);
  CHECK_EQ(values.at("accent").stringValue, std::string("#85dcc4"));
  CHECK_EQ(values.at("text-size").numberValue, 18.0);
  CHECK_EQ(values.at("navigation").stringValue, std::string("sidebar"));
  CHECK_EQ(values.at("compact").boolValue, true);
  CHECK(values.find("injected") == values.end());
  const std::string css = themeOptionCss(manifest.settings, input);
  CHECK(css.find("--theme-text-size: 18px;") != std::string::npos);
  CHECK(css.find("--theme-compact: 1;") != std::string::npos);
  CHECK(css.find("--theme-accent: #85dcc4;") != std::string::npos);
  CHECK(css.find("--theme-navigation: sidebar;") != std::string::npos);
  CHECK(css.rfind(":root {", 0) == 0);
  const nlohmann::json snappedInput = {{"text-size", 14.6}};
  const ThemeValues snapped = normalizeThemeValues(manifest.settings, snappedInput);
  CHECK_EQ(snapped.at("text-size").numberValue, 15.0);

  // Theme ID sanitization and CSS comment metadata.
  CHECK_EQ(sanitizeThemeId("My Theme!"), std::string("my-theme"));
  CHECK_EQ(sanitizeThemeId("---"), std::string("default"));
  CHECK_EQ(sanitizeThemeId(""), std::string("default"));
  const ThemeMeta meta = parseThemeMeta("/**\n * @name My theme\n * @author Your name\n * @version 1.0.0\n * @description A calm green workspace.\n */\n:root{}",
                                        "My Theme");
  CHECK_EQ(meta.id, std::string("my-theme"));
  CHECK_EQ(meta.name, std::string("My theme"));
  CHECK_EQ(meta.author.value_or(""), std::string("Your name"));
  CHECK_EQ(meta.version.value_or(""), std::string("1.0.0"));
  CHECK_EQ(meta.description.value_or(""), std::string("A calm green workspace."));
  const ThemeMeta odd = parseThemeMeta("/** @names Not this @NAME\tLoud * @author\n * @version   \n@version 2 */", "x");
  CHECK_EQ(odd.name, "Loud");
  CHECK(!odd.author);
  CHECK_EQ(odd.version.value_or(""), "2");
  const ThemeMeta plain = parseThemeMeta(":root {}", "Evening-Sky");
  CHECK_EQ(plain.id, std::string("evening-sky"));
  CHECK_EQ(plain.name, std::string("Evening-Sky"));

  // URL rewriting (ported from test-themes.mjs).
  const std::string base = "shard-theme://local/r123/With%20spaces/theme.css";
  const std::string source =
      "/* url(no.png) */ @import \"./sub/style.css\"; :root {--icon-capture:url(\"./a (b)#x.svg\");} "
      "p{content:\"url(no.png)\";background:url(data:image/svg+xml;base64,abc);mask:url(#mask);src:url(./my\\20 font.woff2)}";
  const std::string rewritten = rewriteThemeUrls(source, base);
  CHECK(rewritten.find("@import \"shard-theme://local/r123/With%20spaces/sub/style.css\"") != std::string::npos);
  CHECK(rewritten.find("a%20(b)#x.svg") != std::string::npos);
  CHECK(rewritten.find("my%20font.woff2") != std::string::npos);
  CHECK(rewritten.find("/* url(no.png) */") != std::string::npos);
  CHECK(rewritten.find("content:\"url(no.png)\"") != std::string::npos);
  CHECK(rewritten.find("url(\"#mask\")") != std::string::npos);
  CHECK(rewritten.find("url(\"data:image/svg+xml;base64,abc\")") != std::string::npos);
}

} // namespace shardtest
