// What CSS themes become: values, selectors, shorthands and the notes about
// what is missing.
#include "theme_tests.h"

#include "themes/css/color.h"
#include "themes/css/selector.h"
#include "themes/translator.h"

#include <RmlUi/Core/StyleSheetSpecification.h>

#include <algorithm>
#include <iterator>

using namespace shard::ui::themes;

namespace themetest {

namespace {

constexpr const char* kBase = "body { --bg-0: #101010; --accent: #3a6fe8; --r-sm: 6dp; --r-md: 8dp; --fs-14: 14dp; --font-ui: Inter; --focus: #7ea4f7; --control-radius: 6dp; --media-badge-fg: #ffffff; }";

// Says what it was asked for.
struct FakeAssets : ThemeAssets {
  std::map<std::string, std::string> sheets;
  std::vector<std::string> icons;

  std::string sheet(const std::string& address) override
  {
    if (const auto it = sheets.find(address); it != sheets.end())
      return it->second;
    throw css::Unsupported("There is no such file.");
  }
  std::string picture(const std::string& address, PictureSize size) override
  {
    if (address.find("missing") != std::string::npos)
      throw css::Unsupported("There is no such file.");
    return address.substr(address.rfind('/') + 1) + (size.width > 0 || size.height > 0 ? "@" + std::to_string(static_cast<int>(size.width)) + "x" + std::to_string(static_cast<int>(size.height)) : "");
  }
  void icon(const std::string& file, const std::string& address) override { icons.push_back(file + "=" + address); }
  std::string fontFace(const std::string&, const std::string& family, const std::string&, const std::string&) override { return "Theme " + family; }
  std::string family(const std::vector<std::string>& names) override
  {
    for (const std::string& name : names)
      if (name == "Inter" || name == "Segoe UI")
        return name;
    return "Shard Mono";
  }
};

Translation translate(const std::string& css, FakeAssets& assets, std::map<std::string, std::string> attributes = {}, bool native = false)
{
  TranslatorInput input;
  input.base = kBase;
  input.attributes = std::move(attributes);
  input.sources = {{"t/theme.css", "shard-theme://local/t/theme.css", css, native}};
  input.accepts = acceptsProperty;
  return translateTheme(input, assets);
}

// Only what the theme itself added, without line breaks.
std::string rules(const std::string& css, std::map<std::string, std::string> attributes = {})
{
  FakeAssets assets;
  std::string rcss = translate(css, assets, std::move(attributes)).rcss;
  const std::string last = "--player-overlay-fg: var(--media-badge-fg); }\n"; // what every theme starts with
  rcss = rcss.substr(rcss.find(last) + last.size());
  std::replace(rcss.begin(), rcss.end(), '\n', ' ');
  while (rcss.ends_with(' '))
    rcss.pop_back();
  return rcss;
}

std::string value(const std::string& property, const std::string& css)
{
  const std::string all = rules(".x { " + css + " }");
  const std::string name = " " + property + ": ";
  const size_t at = all.find(name);
  return at == std::string::npos ? "(nothing)" : all.substr(at + name.size(), all.find(';', at) - at - name.size());
}

std::string reason(const std::string& css)
{
  FakeAssets assets;
  const auto notes = translate(css, assets).notes;
  return notes.empty() ? "(nothing)" : std::string(toString(notes[0].kind)) + ": " + notes[0].reason;
}

std::string selector(const std::string& css)
{
  std::string out;
  for (const css::Selector& selector : css::mapSelectors(css))
    out += (out.empty() ? "" : ", ") + (selector.error.empty() ? selector.rcss : "!" + selector.error);
  return out;
}

void testColors()
{
  const auto hex = [](const char* text) {
    const auto color = css::parseColor(text);
    return color ? css::toHex(*color) : std::string("none");
  };
  CHECK_EQ(hex("#fff"), "#ffffff");
  CHECK_EQ(hex("#0005"), "#00000055");
  CHECK_EQ(hex("rgba(102, 157, 255, 0.16)"), "#669dff29");
  CHECK_EQ(hex("rgb(255 0 0 / 50%)"), "#ff000080");
  CHECK_EQ(hex("hsl(120 100% 25%)"), "#008000");
  CHECK_EQ(hex("hsla(210deg, 100%, 50%, .5)"), "#0080ff80");
  CHECK_EQ(hex("hwb(0 20% 20%)"), "#cc3333");
  CHECK_EQ(hex("oklch(62.8% 0.2577 29.23)"), "#ff0000");
  CHECK_EQ(hex("RebeccaPurple"), "#663399");
  CHECK_EQ(hex("transparent"), "#00000000");
  CHECK_EQ(hex("color-mix(in srgb, #85dcc4 17%, transparent)"), "#85dcc42b");
  CHECK_EQ(hex("color-mix(in srgb, #ffffff, #000000)"), "#808080");
  CHECK_EQ(hex("color-mix(in srgb, #ff0000 25%, #0000ff)"), "#4000bf");
  CHECK_EQ(hex("color-mix(in oklab, #ffffff, #000000)"), "#636363");
  CHECK_EQ(hex("#12345"), "none");
  CHECK_EQ(hex("nocolor"), "none");
  CHECK_EQ(hex("rgb(1, 2)"), "none");
}

void testValues()
{
  CHECK_EQ(value("width", "width: 12px"), "12dp");
  CHECK_EQ(value("width", "width: 1.5rem"), "24dp");
  CHECK_EQ(value("width", "width: calc(2 * (10px + 4px) - 1rem)"), "12dp");
  CHECK_EQ(value("width", "width: clamp(10px, 40px, 30px)"), "30dp");
  CHECK_EQ(value("width", "width: calc(100% - 20px)"), "(nothing)");
  CHECK_EQ(value("width", "width: fit-content"), "(nothing)");
  CHECK_EQ(value("letter-spacing", "letter-spacing: -.025em"), "-0.025em");
  CHECK_EQ(value("color", "color: var(--accent)"), "var(--accent)");
  CHECK_EQ(value("color", "color: var(--nothing, #abc)"), "#aabbcc");
  CHECK_EQ(value("color", "color: color-mix(in srgb, var(--accent) 50%, transparent)"), "#3a6fe880");
  CHECK_EQ(value("color", "--own: #ff0000; color: color-mix(in srgb, var(--own) 50%, transparent)"), "#ff000080");
  CHECK_EQ(value("font-size", "font-size: calc(var(--fs-14) * 2)"), "28dp");
  CHECK_EQ(value("opacity", "opacity: 50%"), "0.500000");
  CHECK_EQ(value("transform", "transform: rotate(0.5turn) translateX(4px)"), "rotate(180deg) translateX(4dp)");
  CHECK_EQ(value("filter", "filter: brightness(1.1) blur(4px)"), "brightness(1.1) blur(4dp)");
  CHECK_EQ(value("color", "color: red; color: no-such-color"), "#ff0000"); // like a browser
  CHECK_EQ(reason(".x { color: var(--a) } .y { --a: #fff }"), "(nothing)");
  CHECK_EQ(reason(".x { color: color-mix(in srgb, var(--a), red) } .y { --a: #fff }"),
           "dropped: --a differs from place to place, so the value cannot be worked out in advance.");
  CHECK_EQ(reason(":root { --a: var(--b); --b: var(--a) } .x { width: calc(var(--a) * 2) }").substr(0, 8), "dropped:");
}

void testShorthands()
{
  CHECK_EQ(rules(".x { border: 1px solid var(--accent); }"),
           ".x { border-top-width: 1px; border-top-color: var(--accent); border-right-width: 1px; border-right-color: var(--accent); border-bottom-width: 1px; "
           "border-bottom-color: var(--accent); border-left-width: 1px; border-left-color: var(--accent); }");
  CHECK_EQ(value("border-left-width", "border-left: 3px solid red"), "3dp");
  CHECK_EQ(value("border-left-width", "border: 1px solid red; border-left: none"), "0");
  CHECK_EQ(reason(".x { border-bottom-style: dashed }"), "approximated: Borders are always solid.");
  CHECK_EQ(rules(".x { padding: 1px 2px 3px }"), ".x { padding-top: 1dp; padding-right: 2dp; padding-bottom: 3dp; padding-left: 2dp; }");
  CHECK_EQ(rules(".x { inset: 82px auto 76px 18px }"), ".x { top: 82dp; right: auto; bottom: 76dp; left: 18dp; }");
  CHECK_EQ(rules(".x { margin-inline: 4px 8px }"), ".x { margin-left: 4dp; margin-right: 8dp; }");
  CHECK_EQ(value("border-top-left-radius", "border-radius: 50%"), "999dp");
  CHECK_EQ(value("border-bottom-right-radius", "border-radius: 1px 2px 3px 4px"), "3dp");
  CHECK_EQ(rules(".x { font: italic 600 11px/1.5 \"Segoe UI\", sans-serif }"),
           ".x { font-style: italic; font-weight: 600; font-size: 11dp; line-height: 1.5; font-family: Segoe UI; }");
  CHECK_EQ(value("font-family", "font-family: var(--font-ui)"), "var(--font-ui)");
  CHECK_EQ(value("font-family", "font-family: Nothing, Inter"), "Inter");
  CHECK_EQ(value("box-shadow", "box-shadow: 0 2px 8px #0002, inset 0 1px red"), "0 2dp 8dp #00000022, inset 0 1dp #ff0000");
  CHECK_EQ(value("box-shadow", "outline: 2px solid red"), "#ff0000 0dp 0dp 0dp 2dp");
  CHECK_EQ(value("transition", "transition: background var(--t), color 120ms linear"), "background-color 0.16s cubic-out, color 0.12s linear-in-out");
  CHECK_EQ(value("animation", "animation: spin 2s linear infinite"), "2s linear-in-out infinite spin");
  CHECK_EQ(value("font-effect", "text-shadow: 0 1px 2px #000"), "glow(0dp 2dp 0 1dp #000000)");
  CHECK_EQ(value("cursor", "cursor: not-allowed"), "unavailable");
  // Shorthands with variables win or lose by chance in RmlUi, so none may be left.
  for (const std::string css : {"border: var(--w) solid var(--accent)", "border-color: var(--accent) var(--bg-0)", "border-width: var(--w)", "border-top: 1px solid var(--accent)",
                                "border-block-end: 1px solid var(--accent)", "border-radius: var(--r-md)", "padding: var(--w)", "padding: 1px var(--w)", "padding-inline: var(--w)", "margin: 0 var(--w)",
                                "inset: var(--w)", "gap: var(--w)", "gap: var(--w) 2px", "background: var(--accent)", "font: 600 var(--w) var(--font-ui)", "flex: 0 0 var(--w)",
                                "flex: var(--n)", "overflow: var(--o)", "flex-flow: var(--o)", "transform-origin: var(--w) 0", "perspective-origin: var(--w) 0", "outline: 1px solid var(--accent)"}) {
    const std::string all = rules(":root { --w: 3px; --n: 1; --o: auto } .x { " + css + " }");
    const std::string out = all.find(".x {") == std::string::npos ? "" : all.substr(all.find(".x {") + 4);
    for (size_t at = 0; at < out.size();) {
      const size_t end = std::min(out.find(';', at), out.size()), colon = out.find(':', at);
      if (colon < end && out.substr(colon, end - colon).find("var(") != std::string::npos) {
        const size_t name = out.find_first_not_of(' ', at);
        CHECK_EQ(css + " -> " + out.substr(name, colon - name) + (Rml::StyleSheetSpecification::GetShorthandId(out.substr(name, colon - name)) == Rml::ShorthandId::Invalid ? "" : " is a shorthand"),
                 css + " -> " + out.substr(name, colon - name));
      }
      at = end + 1;
    }
  }
  CHECK_EQ(value("gap", "gap: var(--r-md) 2px"), "8dp 2dp");
  CHECK_EQ(reason(".x { display: grid }"), "dropped: \"display: grid\" is not available here.");
  CHECK_EQ(reason(".x { user-select: none }"), "ignored: This is about browsers.");
}

void testBackgrounds()
{
  CHECK_EQ(rules(".x { background: #123 }"), ".x { background-color: #112233; decorator: none; }");
  CHECK_EQ(rules(".x { background: none }"), ".x { background-color: #00000000; decorator: none; }");
  CHECK_EQ(rules(".x { background: radial-gradient(1100px 520px at 85% -10%, rgba(79, 140, 255, .1), transparent 60%), var(--bg-0) }"),
           ".x { background-color: var(--bg-0); decorator: radial-gradient(ellipse 1100dp 520dp at 85% -10%, #4f8cff1a, #00000000 60%); }");
  CHECK_EQ(value("decorator", "background: linear-gradient(to right, red, var(--accent) 24%, blue)"), "linear-gradient(to right, #ff0000, var(--accent) 24%, #0000ff)");
  CHECK_EQ(value("decorator", "background: linear-gradient(red, blue)"), "linear-gradient(#ff0000, #0000ff)");
  CHECK_EQ(value("decorator", "background: var(--accent-grad)"), "linear-gradient(var(--accent), var(--accent))");
  CHECK_EQ(value("decorator", "background: url(./a/star.png) right 10% center / cover no-repeat"), "image(\"star.png\" none cover 90% 50%)");
  CHECK_EQ(value("decorator", "background: url('a.svg') right center / auto 100% no-repeat"), "image(\"a.svg\" none contain 100% 50%)");
  CHECK_EQ(value("decorator", "background: url('a.svg')"), "image(\"a.svg\" none repeat 0% 0%)");
  CHECK_EQ(value("decorator", "background-image: url('a.svg'); background-size: 24px; background-repeat: no-repeat"), "image(\"a.svg@24x0\" none scale-none 0% 0%)");
  CHECK_EQ(value("decorator", "background: conic-gradient(from 90deg at 10% 20%, red, blue)"), "conic-gradient(from 90deg at 10% 20%, #ff0000, #0000ff)");
  CHECK_EQ(reason(".x { background: url('missing.png') }"), "dropped: There is no such file.");
  // Words around the picture belong into "background".
  CHECK_EQ(reason(".x { background-image: url(a.png) no-repeat }"), "dropped: \"url(\"shard-theme://local/t/a.png\") no-repeat\" is not a picture.");
  CHECK_EQ(reason(".x { background-image: urls }"), "dropped: \"urls\" is not a picture.");
  CHECK_EQ(reason(".x { background-image: url( }"), "dropped: \"url( }\" is not a picture.");
  CHECK_EQ(reason(".x { background-image: image-set(\"a.png\" 1x) }"), "dropped: \"image-set(\"a.png\" 1x)\" is not a picture.");
  CHECK_EQ(reason(".x { background-size: cover }"), "dropped: This only works in the same rule as the picture.");
}

void testSelectors()
{
  CHECK_EQ(selector(":root"), "body");
  CHECK_EQ(selector("html body .btn"), "body .btn");
  CHECK_EQ(selector(":root[data-theme-compact='true'] .card"), "body[data-theme-compact=\"true\"] [data-shard-component=\"card\"]");
  CHECK_EQ(selector(".btn:disabled, .btn:is(:hover, :focus)"), ".btn[disabled], .btn:hover, .btn:focus");
  CHECK_EQ(selector("[data-shard-nav]"), "[data-shard-nav].nav__item");
  CHECK_EQ(selector(".app__bar .nav > .nav__item"), ".nav > .nav__item");
  CHECK_EQ(selector(".capture__title"), "h1.ellipsis");
  CHECK_EQ(selector(".capture .capture__subject"), "[data-shard-page=\"capture\"] .session__line");
  CHECK_EQ(selector(".badge.badge--dur"), ".clip__badge.badge--dur");
  CHECK_EQ(selector(".chip, .card"), "!This app has no chips. What is captured is shown as text., [data-shard-component=\"card\"]");
  CHECK_EQ(selector(".card .card__foot"), "!Cards have no footer in this app.");
  for (const char* gone : {"card-footer", "console-pagination", "settings-navigation-divider"})
    CHECK(selector("[data-shard-slot='" + std::string(gone) + "']:hover").starts_with("!"));
  CHECK_EQ(selector("input[type=checkbox]"), "shard-switch");
  CHECK_EQ(selector(".input:focus"), "input.text:focus, input.password:focus, .field__box:focus");
  CHECK_EQ(selector("[data-icon=trash]:hover"), "shard-icon[name=\"trash-2\"]:hover");
  CHECK_EQ(selector(".list::-webkit-scrollbar-thumb"), ".list sliderbar");
  CHECK_EQ(selector("::-webkit-scrollbar-thumb:hover"), "sliderbar:hover");
  CHECK_EQ(selector(".a:not(.card, :disabled)"), ".a:not([data-shard-component=\"card\"], [disabled])");
  CHECK_EQ(selector("li:nth-child( 2N+1 )"), "li:nth-child(2n+1)");
  CHECK_EQ(selector(".a::before"), "!::before exists only for the window here, as html::before or [data-shard-component=\"app\"]::before.");
  // Where themes put their wallpaper.
  CHECK_EQ(selector("body::before"), "body .backdrop--before");
  CHECK_EQ(selector(".app:after"), "[data-shard-component=\"app\"] .backdrop--after");
  CHECK_EQ(selector(":root[data-theme-background=\"quiet\"] [data-shard-component=\"app\"]::before"),
           "body[data-theme-background=\"quiet\"] [data-shard-component=\"app\"] .backdrop--before");
  CHECK_EQ(selector(".a:has(.b)"), "!:has(.b) is not available.");
  CHECK_EQ(selector(".a, .b { "), ".a, !The selector cannot be read.");
  CHECK_EQ(selector("[data-x=\"a b\" i]"), "!Matching attributes without regard to case is not available.");
  // Menus and dialogs are above the page here, not inside of it.
  CHECK_EQ(selector("[data-shard-page=\"settings\"] .card [data-shard-component=select-menu] [role=option]"),
           "body[data-page=\"settings\"] [data-shard-component=\"select-menu\"] [role=\"option\"]");
  CHECK_EQ(selector(":root[data-theme-a='x'] [data-shard-page=\"library\"] > [data-shard-component=modal]"),
           "body[data-theme-a=\"x\"][data-page=\"library\"] [data-shard-component=\"modal\"]");
  CHECK_EQ(selector("[data-shard-page=library] .card"), "[data-shard-page=\"library\"] [data-shard-component=\"card\"]");
  // A list of lists must not grow without end.
  std::string nested = ".x";
  for (int i = 0; i < 4; ++i)
    nested = ":is(" + nested + "," + nested + "," + nested + "," + nested + ")";
  CHECK(css::mapSelectors(nested + nested + nested + nested).size() <= 64);
}

void testRules()
{
  CHECK_EQ(rules("@media screen and (min-width: 1000px) { .x { width: 1px } }"), "@media (min-width: 1000dp) { .x { width: 1dp; } }");
  CHECK_EQ(rules("@media (600px <= width < 900px) { .x { width: 1px } }"), "@media (min-width: 600dp) and (max-width: 900dp) { .x { width: 1dp; } }");
  CHECK_EQ(rules("@media print { .x { width: 1px } } @media (prefers-color-scheme: dark) { .y { width: 1px } }"), ".y { width: 1dp; }");
  CHECK_EQ(rules("@media (min-width: 10px) { @media (max-width: 20px), (min-height: 5px) { .x { width: 1px } } }"),
           "@media (min-width: 10dp) and (max-width: 20dp) { .x { width: 1dp; } } @media (min-width: 10dp) and (min-height: 5dp) { .x { width: 1dp; } }");
  CHECK_EQ(reason("@media (prefers-reduced-motion: reduce) { .btn { transition: none } }"), "dropped: prefers-reduced-motion is not available.");
  CHECK_EQ(rules("@supports (display: grid) { .x { width: 1px } } @layer a { .y { width: 1px } }"), ".x { width: 1dp; } .y { width: 1dp; }");
  CHECK_EQ(rules(".a { width: 1px; &:hover { width: 2px } .b, .c & { width: 3px } }"), ".a { width: 1dp; } .a:hover { width: 2dp; } .a .b, .c .a { width: 3dp; }");
  CHECK_EQ(rules(".a { color: red !important; width: 1px }"), ".a { width: 1dp; } .a:not(#_):not(#_) { color: #ff0000; }");
  CHECK_EQ(rules("@keyframes in { from { opacity: 0 } 50% { width: 4px } }"), "@keyframes in { from { opacity: 0; } 50% { width: 4dp; } }");
  CHECK_EQ(rules(".a{}/* { */ .b { color: red /* ; */ ; } .c { color: red"), ".b { color: #ff0000; } .c { color: #ff0000; }");
  CHECK_EQ(reason("[data-shard-component=\"navigation\"] { position: fixed }"), "dropped: The app decides where this part of the window is and how large.");
  // The parts of the timeline are drawn and not laid out.
  CHECK_EQ(rules("[data-shard-component=timeline-segment][data-selected=true], .card { border-color: var(--accent); background: #123; height: 40px }"),
           "[data-shard-component=\"card\"] { border-top-color: var(--accent); border-right-color: var(--accent); border-bottom-color: var(--accent); border-left-color: var(--accent); "
           "background-color: #112233; height: 40dp; decorator: none; } "
           "[data-shard-component=\"timeline-segment\"][data-selected=\"true\"] { border-top-color: var(--accent); border-right-color: var(--accent); border-bottom-color: var(--accent); "
           "border-left-color: var(--accent); background-color: #112233; decorator: none; }");
  CHECK_EQ(rules("[data-shard-component=audio-clip] { color: var(--track-color); background: color-mix(in srgb, var(--accent) 50%, transparent) } .editor-body { height: var(--editor-timeline-h) }"),
           "[data-shard-component=\"audio-clip\"] { color: var(--track-color); background-color: #3a6fe880; decorator: none; } .editor-body { height: var(--editor-timeline-h); }");
  for (const std::string hook : {"component=timeline-segment", "component=audio-clip", "component=audio-track", "slot=timeline-audio-mix", "slot=timeline-audio-only", "slot=timeline-export-range",
                                 "slot=timeline-lag", "slot=timeline-snap-guide"}) {
    const std::string part = "[data-shard-" + hook + "]";
    CHECK_EQ(reason(part + " { border: 2px solid red; border-radius: var(--r-sm); background-color: #123; opacity: .5 }"), "(nothing)");
    for (const std::string declaration : {"height: 10px", "box-shadow: 0 1px 2px red", "background: linear-gradient(red, blue)", "display: none", "filter: blur(2px)", "transform: scale(2)"})
      CHECK_EQ(reason(part + " { " + declaration + " }"), "dropped: The timeline draws this part and only takes its colours, borders, corners and opacity.");
    CHECK_EQ(reason(part + ":hover { opacity: 1 }"), "dropped: The timeline draws this part, which does not know about the pointer.");
  }
  CHECK_EQ(rules("[data-shard-component=\"navigation\"], .card { margin-left: 0; color: red }"),
           "[data-shard-component=\"card\"] { margin-left: 0; color: #ff0000; } [data-shard-component=\"navigation\"] { color: #ff0000; }");
}

void testVariables()
{
  // Only the options that are set count, and later or more specific rules win.
  const std::string css = ":root { --a: #ff0000; --mix: color-mix(in srgb, var(--a), transparent) }"
                          ":root[data-theme-x=\"on\"] { --a: #00ff00 } :root { --a: #0000ff }";
  FakeAssets assets;
  CHECK_EQ(translate(css, assets).variables.at("--mix"), "#0000ff80");
  CHECK_EQ(translate(css, assets, {{"data-theme-x", "on"}}).variables.at("--mix"), "#00ff0080");
  CHECK_EQ(translate(css, assets, {{"data-theme-x", "off"}}).variables.at("--a"), "#0000ff");
  CHECK_EQ(translate(":root { --focus: 0 0 0 3px rgba(1, 2, 3, .2) }", assets).variables.at("--focus"), "#010203");
  CHECK_EQ(translate(":root { --accent: #abcdef }", assets).variables.at("--focus"), "#abcdef");
  CHECK_EQ(translate(":root { --bg-0: #abcdef }", assets).variables.at("--focus"), "#7ea4f7");
  CHECK_EQ(translate(":root { --accent: #abcdef; --focus: 0 0 2px red }", assets).variables.at("--focus"), "#ff0000");
  CHECK_EQ(translate(":root { --font-ui: \"Nothing\", \"Segoe UI\", sans-serif }", assets).rcss.find("--font-ui: Segoe UI;") != std::string::npos, true);
  CHECK_EQ(translate(":root { --window-controls-w: 4px }", assets).notes.size(), 1u);
  // Variables that are only used by themes which set them.
  const std::string gradient = ".btn--primary, .toggle[data-checked=\"true\"] .toggle__track, shard-meter[plain] div { decorator: linear-gradient(#ff0000, #0000ff); }";
  CHECK(translate(":root { --accent-grad: linear-gradient(red, blue) }", assets).rcss.find(gradient) != std::string::npos);
  CHECK(translate(":root { --shadow-3: 0 1px red }", assets).rcss.find(".modal__panel { box-shadow: 0 1dp #ff0000; }") != std::string::npos);
  CHECK(translate(":root { --accent: red }", assets).rcss.find(".btn--primary") == std::string::npos);

  const auto icons = translate(":root { --icon-capture: url(./orbit.svg); --icon-x: none }", assets);
  CHECK_EQ(assets.icons.size(), 1u);
  CHECK_EQ(assets.icons[0], "video=shard-theme://local/t/orbit.svg");
  CHECK_EQ(icons.notes.size(), 1u);
  CHECK_EQ(icons.notes[0].property, "--icon-x");
  for (const char* unused : {"fit", "back", "bell-off", "clock", "overlay"})
    CHECK_EQ(reason(":root { --icon-" + std::string(unused) + ": url(./orbit.svg) }"), "dropped: This app does not use this icon.");
}

void testImports()
{
  FakeAssets assets;
  assets.sheets["shard-theme://local/t/pages/a.css"] = "@import \"a.css\"; @import './b.css' (min-width: 5px); .a { background: url(star.png) }";
  assets.sheets["shard-theme://local/t/pages/b.css"] = ".b { width: 1px }";
  const Translation result = translate("@import url('pages/a.css'); @import 'gone.css'; .c { width: 1px }", assets);
  const size_t a = result.rcss.find("image(\"star.png\""), b = result.rcss.find("@media (min-width: 5dp) {\n.b {"), c = result.rcss.find(".c {");
  CHECK(b < a && a < c && c != std::string::npos);
  // The sheet that imports itself ends, and the missing one is reported.
  CHECK(std::any_of(result.notes.begin(), result.notes.end(), [](const ThemeNote& n) { return n.reason == "The style sheet imports itself." && n.file == "t/pages/a.css"; }));
  CHECK(std::any_of(result.notes.begin(), result.notes.end(), [](const ThemeNote& n) { return n.reason == "There is no such file." && n.line == 1; }));

  assets.sheets.clear();
  const Translation fonts = translate("@font-face { font-family: 'Display'; src: url(d.woff2) format('woff2') }\n:root { --font-ui: Display, serif } .a { font-family: display }", assets);
  CHECK(fonts.rcss.find("--font-ui: Theme Display;") != std::string::npos);
  CHECK(fonts.rcss.find(".a { font-family: Theme Display; }") != std::string::npos);
}

void testNative()
{
  FakeAssets assets;
  assets.sheets["shard-theme://local/t/more.rcss"] = ".more { color: var(--bg-0); }";
  const Translation result = translate("@import \"more.rcss\"; body { --bg-0: #123456; --icon-x: url(x.svg); }\n"
                                       ".a { decorator: image(url(\"a.png\") none cover); width: 3dp; }\n@media (min-width: 5dp) { .b { width: 1px; } }",
                                       assets, {}, true);
  CHECK(result.rcss.find(".more { color: var(--bg-0); }") != std::string::npos);
  CHECK(result.rcss.find("body { --bg-0: #123456; }") != std::string::npos);
  CHECK(result.rcss.find(".a { decorator: image(\"a.png\" none cover); width: 3dp; }") != std::string::npos);
  CHECK(result.rcss.find("@media (min-width: 5dp) {\n.b { width: 1px; }") != std::string::npos);
  CHECK(result.rcss.find("--focus") == std::string::npos);
  CHECK_EQ(result.variables.at("--bg-0"), "#123456");
  CHECK_EQ(assets.icons.size(), 1u);
  CHECK_EQ(result.notes.size(), 0u);
  CHECK_EQ(translate(".a { border-color: var(--bg-0); border-top-color: var(--bg-0); border-color: red }", assets, {}, true).notes.size(), 1u);
}

// The later sheet wins, whichever of the two languages it is written in, as it
// does in the app. Calculations have to use the same value.
void testMixedSources()
{
  const auto both = [](const ThemeSource& first, const ThemeSource& second, std::map<std::string, std::string> attributes = {}) {
    FakeAssets assets;
    TranslatorInput input;
    input.base = kBase;
    input.attributes = std::move(attributes);
    input.sources = {first, second};
    input.accepts = acceptsProperty;
    return translateTheme(input, assets);
  };
  const ThemeSource native{"a.rcss", "shard-theme://local/a.rcss", "body { --accent: #111111; } body[data-theme-dim=\"true\"] { --accent: #222222; } .card { --accent: #333333; }", true};
  const ThemeSource custom{"custom.css", "shard-theme://local/custom.css", ":root { --accent: #ff0000 } .x { color: color-mix(in srgb, var(--accent), var(--accent)) }", false};
  const Translation later = both(native, custom);
  CHECK_EQ(later.variables.at("--accent"), "#ff0000");
  CHECK(later.rcss.find(".x { color: #ff0000; }") != std::string::npos);
  CHECK_EQ(both(custom, native).variables.at("--accent"), "#111111");
  CHECK(both(custom, native).rcss.find(".x { color: #111111; }") != std::string::npos);
  // More specific wins before that.
  CHECK_EQ(both(native, custom, {{"data-theme-dim", "true"}}).variables.at("--accent"), "#222222");
}

// Nothing a theme contains may bring the app down.
std::string repeat(const std::string& text, int count, const char* separator = "")
{
  std::string out;
  for (int i = 0; i < count; ++i)
    out += (i ? separator : "") + text;
  return out;
}

// Calls `make` with 0, 1, 2, ...
template <class F> std::string series(int count, F&& make)
{
  std::string out;
  for (int i = 0; i < count; ++i)
    out += make(std::to_string(i), std::to_string(i > 0 ? i - 1 : 0));
  return out;
}

// Files below 2 MB that would take minutes or gigabytes without limits.
void testLimits()
{
#ifdef NDEBUG
  constexpr double kSlowest = 6; // half a second as a rule; slower cores need a few
#else
  constexpr double kSlowest = 60;
#endif
  const std::string list = ":is(" + repeat(".input", 40, ",") + ")";
  const std::string large(60'000, 'x');
  const std::vector<std::pair<const char*, std::string>> cases = {
      {"variables that resolve to nothing", ":root { " + series(23, [](auto i, auto before) { return "--v" + i + ": " + (i == "0" ? "var(--none,)" : repeat("var(--v" + before + ")", 10)) + "; "; }) + "}"},
      {"variables that double", ":root { --v0x: 12345678 12345678; " + series(23, [](auto i, auto before) { return i == "0" ? std::string() : "--v" + i + "x: " + repeat("var(--v" + before + "x)", 2, " ") + "; "; }) + "}" +
                                    series(20'000, [](auto i, auto) { return ".a" + i + "{margin:var(--v12x)}"; })},
      {"variables in a chain", ":root { --v0: #123456; " + series(60'000, [](auto i, auto before) { return i == "0" ? std::string() : "--v" + i + ": var(--v" + before + "); "; }) + "}"},
      {"lists in lists", repeat(":not(" + repeat(":not(" + repeat(":is(" + repeat(".input", 8, ",") + ")", 8, ",") + ")", 8, ",") + ")", 6, ",") + " { color: red }"},
      {"lists in many rules", repeat(":not(" + repeat(":not(" + repeat(".input", 60, ",") + ")", 8, ",") + ") { color: red }\n", 500)},
      {"lists side by side", repeat(list + " " + list + " { color: red }\n", 3000)},
      {"elements in a row", repeat(repeat("html", 800, " ") + " { color: red }\n", 450)},
      {"nested rules", repeat("." + std::string(3000, 'a'), 1) + " {" + repeat("b{c:d}", 300'000) + "}"},
      {"rules that grow", repeat("&,&{", 14) + "color:red" + repeat("}", 14)},
      {"declarations in one rule", ".a {" + series(150'000, [](auto i, auto) { return "a" + i + ":1;"; }) + "}"},
      {"variables in one rule", ".a {" + series(150'000, [](auto i, auto) { return "--a" + i + ":1;"; }) + "}"},
      {"problems", series(100'000, [](auto i, auto) { return ".a{b" + i + ":1}"; })},
      {"transitions", repeat(".a { transition: " + series(8'000, [](auto i, auto) { return (i == "0" ? "" : ",") + ("p" + i) + " 1s"; }) + " }\n", 15)},
      {"conditions", "@media " + repeat("(min-width:1px)", 60, ",") + " {" + repeat(".a{color:red}", 100'000) + "}"},
      {"a long condition", "@media (min-width: 1px) " + std::string(900'000, ' ') + "and (max-width: 2px) {" + repeat(".a{color:red}", 70'000) + "}"},
      {"conditions in conditions", repeat("@media (min-width:1px),(max-width:2px) {", 12) + repeat(".a{color:red}", 100'000) + repeat("}", 12)},
      {"layers", ".a { background: " + repeat("url(a)", 9'000, ",") + ";" + repeat("background-size:1px;", 80'000) + "}"},
      {"keyframes", "@keyframes " + std::string(900'000, 'k') + " {" + repeat("from{color:red}", 60'000) + "}"},
      {"gradients", repeat(".a { background: linear-gradient(" + repeat("red 1px", 7'000, ",") + ") }\n", 30)},
      {"brackets", repeat(".a { width: " + repeat("calc(", 30'000) + " }\n", 10)},
      {"open brackets", ".a { width: " + repeat("(", 1'900'000)},
      {"long values", repeat(".a { margin: " + large + " }\n", 30)},
      {"rules", repeat("a{color:red}", 160'000)},
  };
  for (const bool variablesOnly : {false, true})
    for (const auto& [name, css] : cases) {
      CHECK(css.size() < 2 * 1024 * 1024);
      FakeAssets assets;
      TranslatorInput input;
      input.base = kBase;
      input.sources = {{"t/theme.css", "shard-theme://local/t/theme.css", css, false}};
      input.accepts = acceptsProperty;
      input.variablesOnly = variablesOnly;
      const double start = themetest::cpuSeconds();
      const Translation result = translateTheme(input, assets);
      const double seconds = themetest::cpuSeconds() - start;
      const bool fine = seconds < kSlowest && result.rcss.size() <= 4 * 1024 * 1024 && result.notes.size() <= 501 && (result.complete || !result.notes.empty());
      if (!fine)
        std::printf("%s: %.3f s, %zu bytes, %zu notes\n", name, seconds, result.rcss.size(), result.notes.size());
      CHECK(fine);
    }

  // What was finished before stays, and the note says where it ended.
  FakeAssets assets;
  const std::string nothing = series(23, [](auto i, auto before) { return "--v" + i + ": " + (i == "0" ? "var(--none,)" : repeat("var(--v" + before + ")", 10)) + "; "; });
  const Translation ended = translate(".first { color: #ff0000 }\n.second { " + nothing + "}\n.third { color: #ff0000 }", assets);
  CHECK(!ended.complete);
  CHECK(ended.rcss.find(".first { color: #ff0000; }") != std::string::npos);
  CHECK_EQ(ended.notes.back().reason, "This takes too long to work out. The rest of the theme was left out.");
  CHECK_EQ(ended.notes.back().file, "t/theme.css");
  CHECK_EQ(ended.notes.back().line, 2);
  // A long list of small problems does not bury the rest.
  const auto notes = translate(series(700, [](auto i, auto) { return ".a" + i + "{nothing" + i + ":1}"; }), assets).notes;
  CHECK_EQ(notes.size(), size_t{501});
  CHECK_EQ(notes.back().reason, "There is more like this, which is not listed.");
  CHECK_EQ(reason(repeat(":is(" + repeat(".a", 20, ",") + ")", 3) + " { color: red }"), "dropped: The selector stands for too many others.");
}

void testGarbage()
{
  FakeAssets assets;
  for (const char* css : {"", "}", "{", "{{{{", "@", "@media", "@import", "@import url(", ".a { : ; :: }", ".a { color: ", ".a { color: rgb( }", ".a { width: calc( }",
                          ".a { width: calc(1px + ) }", ".a { width: calc(1px / 0) }", ".a { background: url( }", ".a { background: linear-gradient() }",
                          ".a { background: / / }", ".a { border: }", ".a { border-radius: / }", ".a { border-radius: / 1px }", ".a { font: / }", ".a { transition: , }",
                          ".a { margin: 1 2 3 4 5 }", ".a { margin-inline: ; }", ":is( { color: red }", ":not() { color: red }", "[=] { color: red }", "[] { color: red }",
                          ". { color: red }", "a > > b { color: red }", "\\", ".a\\", "\"", "/*", "@font-face { src: url() }", "@media (min-width) { .a { color: red } }",
                          "@media ( < ) { .a { color: red } }", "@media ((( { .a { color: red } }", ":root { --a: var(); --b: var(--b); --c: var(,) }", ".a { color: var( }",
                          ":not(:not(:not(:not(:not(:not(:not(a))))))) { color: red }", ".a { color: color-mix(in srgb, red" , ".a { background-size: }", ".a { background-image: ; background-size: , }", "@import ''; @import a b c;", ":nth-child( { color: red }"}) {
    translate(css, assets);
    ++shardtest::gChecks;
  }
  std::string deep;
  for (int i = 0; i < 200'000; ++i)
    deep += "(";
  translate(".a { color: " + deep + " }", assets);
  translate(deep, assets);
  std::string nested;
  for (int i = 0; i < 100'000; ++i)
    nested += "a{";
  translate(nested, assets);
  std::string bomb = ":root { --v0: 1px 1px;";
  for (int i = 1; i < 40; ++i)
    bomb += "--v" + std::to_string(i) + ": var(--v" + std::to_string(i - 1) + ") var(--v" + std::to_string(i - 1) + ");";
  translate(bomb + "} .a { margin: var(--v39) }", assets);
  CHECK_EQ(value("font-family", "font-family: '\\D800 x', 'Segoe UI'"), "Segoe UI");
  CHECK(rules(".\xFFz { width: 1px }") == ".\xEF\xBF\xBDz { width: 1dp; }");
  ++shardtest::gChecks;

  // Properties with values made for others, and pieces left out or cut in two.
  static constexpr const char* kPieces[] = {
      "url(a.png)", "url('a.png')", "url(", "urls", "none", "no-repeat", "cover", "/", ",", " ", "(", ")", "\"", "'", "\\", "var(--a)", "var(--b, 1px)", "var(", "var()", "calc(1px + 2%)", "calc(", "min()",
      "1px", "50%", "0", "-3em", "1e9px", ".", "+", "#fff", "#", "red", "rgb(1 2 3 / .5)", "color-mix(in srgb, red, var(--a))", "color-mix(", "linear-gradient(red, blue)", "linear-gradient(", "radial-gradient(at center, red)",
      "conic-gradient(from 1deg, red 0, blue)", "solid", "dashed", "inherit", "in", "at", "to", "160ms", "ease", "cubic-bezier(1,2)", "infinite", "bold", "Inter", "!important", "{", "}", ";", ":is(.a, .b)", ":not(", "[a=b]", "[", "&", "\xC3", "\xFF", "\n", "/*", "*/"};
  static constexpr const char* kNames[] = {
      "background", "background-image", "background-size", "background-position", "background-repeat", "border", "border-width", "border-style", "border-color", "border-top", "border-radius", "outline", "margin",
      "inset", "padding-inline", "inset-block-end", "font", "font-family", "text-shadow", "text-decoration", "box-shadow", "cursor", "opacity", "transition", "animation", "overflow", "transform", "filter", "mask-image", "width",
      "color", "gap", "--a", "--b", "--focus", "--font-ui", "--icon-film", "--accent", "@import", "@media", "@font-face", "@keyframes x"};
  unsigned state = 1;
  const auto pick = [&](const auto& list) {
    state = state * 1103515245 + 12345;
    return list[(state >> 16) % std::size(list)];
  };
  for (int i = 0; i < 1500; ++i) {
    std::string css = i % 5 ? ".a { " : ":root { ";
    for (int d = 0; d < 4; ++d) {
      css += pick(kNames) + std::string(i % 7 ? ": " : " ");
      for (int p = 0; p < 1 + i % 6; ++p)
        css += pick(kPieces) + std::string(p % 2 ? " " : "");
      css += "; ";
    }
    translate(css + "}", assets, {}, i % 11 == 0);
  }
  ++shardtest::gChecks;
}

} // namespace

void testTranslator()
{
  testColors();
  testValues();
  testShorthands();
  testBackgrounds();
  testSelectors();
  testRules();
  testVariables();
  testImports();
  testNative();
  testMixedSources();
  testLimits();
  testGarbage();
}

} // namespace themetest
