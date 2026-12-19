// Pictures and drawings from themes: what is refused before a library decodes it.
#include "theme_tests.h"

#include "themes/css/value.h"
#include "themes/file_kind.h"
#include "themes/svg/drawing.h"
#include "themes/svg/svg_scan.h"
#include "themes/theme_files.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>

using namespace shard::ui::themes;

namespace {

std::string repeat(const std::string& text, int count)
{
  std::string out;
  for (int i = 0; i < count; ++i)
    out += text;
  return out;
}

std::string svg(const std::string& inner) { return "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 1000 1000\">" + inner + "</svg>"; }

// What is wrong with a drawing; empty if it can be used.
std::string problem(const std::string& text)
{
  try {
    scanSvg(text);
    return "";
  } catch (const css::Unsupported& error) {
    return error.what();
  }
}

// How long it takes, or why it cannot be drawn.
std::string cost(const std::string& inner, double most = 1000)
{
  try {
    return Drawing(svg(inner)).drawingTime(2048, 2048) > most ? "too long" : "";
  } catch (const css::Unsupported& error) {
    return error.what();
  }
}

std::string bytes(std::initializer_list<int> values)
{
  std::string out;
  for (const int value : values)
    out += static_cast<char>(value);
  return out;
}

std::string png(int width, int height)
{
  return "\x89PNG\r\n\x1a\n" + bytes({0, 0, 0, 13}) + "IHDR" + bytes({width >> 24 & 255, width >> 16 & 255, width >> 8 & 255, width & 255}) +
         bytes({height >> 24 & 255, height >> 16 & 255, height >> 8 & 255, height & 255}) + bytes({8, 6, 0, 0, 0});
}

std::string jpegFrame(int width, int height) { return bytes({0xFF, 0xC0, 0, 11, 8, height >> 8, height & 255, width >> 8, width & 255, 1, 1, 0x11, 0}); }

void testPixelCount()
{
  CHECK_EQ(pixelCount(png(640, 360)), uint64_t{640 * 360});
  CHECK_EQ(pixelCount(png(0x7fffffff, 0x7fffffff)), uint64_t{0x7fffffff} * 0x7fffffff);
  CHECK_EQ(pixelCount("GIF89a" + bytes({0x40, 0x01, 0xC8, 0})), uint64_t{320 * 200});
  const std::string start = bytes({0xFF, 0xD8, 0xFF, 0xE0, 0, 4, 0xFF, 0xC0}); // a segment that looks like another one inside
  const std::string scan = bytes({0xFF, 0xDA, 0, 2, 0x12, 0xFF, 0, 0x34, 0xFF, 0xD0, 0x56});
  CHECK_EQ(pixelCount(start + jpegFrame(800, 600) + scan), uint64_t{800 * 600});
  // A second size behind the picture counts too: which one is used depends on the decoder.
  CHECK_EQ(pixelCount(start + jpegFrame(8, 6) + scan + jpegFrame(60000, 60000)), uint64_t{60000} * 60000);
  const auto webp = [](const std::string& chunks) { return "RIFF" + bytes({0, 0, 0, 0}) + "WEBP" + chunks; };
  const std::string lossy = "VP8 " + bytes({10, 0, 0, 0, 0, 0, 0, 0x9D, 0x01, 0x2A, 0x80, 0x02, 0x68, 0x01});
  CHECK_EQ(pixelCount(webp(lossy)), uint64_t{640 * 360});
  CHECK_EQ(pixelCount(webp("VP8X" + bytes({10, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0xFF, 0xFF, 0}) + lossy)), uint64_t{65536} * 65536);
  CHECK_EQ(pixelCount(webp("VP8L" + bytes({5, 0, 0, 0, 0x2F, 0x7F, 0x82, 0x59, 0}))), uint64_t{640 * 359});
  for (const std::string& cut : {std::string("\x89PNG\r\n\x1a\n"), bytes({0xFF, 0xD8, 0xFF}), webp("VP8"), std::string("text"), std::string()})
    CHECK_EQ(pixelCount(cut), uint64_t{0});
  CHECK_EQ(decodeBase64(encodeBase64("any bytes \xFF\x00!")), "any bytes \xFF");
}

// What the app and drawing programs write has to pass.
void testOrdinaryDrawings()
{
  for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(SHARD_SOURCE_DIR) / "ui/assets/icons")) {
    if (entry.path().extension() != ".svg")
      continue;
    std::ifstream in(entry.path(), std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    CHECK_EQ(problem(text.str()), "");
    CHECK(Drawing(text.str()).drawingTime(128, 128) < 50);
  }

  // Illustrator: entities, classes and clip paths.
  const std::string illustrator = R"svg(<?xml version="1.0" encoding="utf-8"?>
<!-- Generator: Adobe Illustrator -->
<!DOCTYPE svg PUBLIC "-//W3C//DTD SVG 1.1//EN" "http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd" [
  <!ENTITY ns_svg "http://www.w3.org/2000/svg">
]>
<svg version="1.1" xmlns="&ns_svg;" xmlns:xlink="http://www.w3.org/1999/xlink" viewBox="0 0 800 600" xml:space="preserve">
<style type="text/css"><![CDATA[ /* classes */ .st0{clip-path:url(#b);} .st1,.st2{fill:url(#g);stroke:#231F20;stroke-dasharray:4,2;} @media print{.st0{display:none}} ]]></style>
<metadata><rdf:RDF><x:use xlink:href="http://example.com"/></rdf:RDF></metadata>
<defs><rect id="a" width="800" height="600"/><linearGradient id="g"><stop offset="0" style="stop-color:#FFF"/></linearGradient></defs>
<clipPath id="b"><use xlink:href="#a" style="overflow:visible;"/></clipPath>
<a xlink:href="https://example.com/"><g class="st0"><path class="st1" d="M1,1c2,2,3,3,4,4z"/></g></a>
</svg>
)svg";
  CHECK_EQ(problem(illustrator), "");
  CHECK(Drawing(illustrator).drawingTime(2048, 1536) < 1000);

  // Figma: a picture in a pattern, and a mask.
  const std::string picture = "data:image/png;base64," + encodeBase64(png(400, 300));
  const std::string figma = R"svg(<svg width="400" height="300" viewBox="0 0 400 300" fill="none" xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
<mask id="m" style="mask-type:alpha" maskUnits="userSpaceOnUse" x="0" y="0" width="400" height="300"><rect width="400" height="300" rx="16" fill="#D9D9D9"/></mask>
<g mask="url(#m)"><g filter="url(#f)"><rect width="400" height="300" fill="url(#p)"/></g><circle cx="90" cy="40" r="30" fill="black" fill-opacity="0.2"/></g>
<defs><filter id="f"><feFlood flood-opacity="0"/></filter><pattern id="p" patternContentUnits="objectBoundingBox" width="1" height="1"><use xlink:href="#i" transform="scale(0.0025)"/></pattern>
<image id="i" width="400" height="300" xlink:href=")svg" + picture + R"svg("/></defs></svg>)svg";
  CHECK_EQ(problem(figma), "");
  CHECK(Drawing(figma).drawingTime(2048, 1536) < 1000);
  CHECK_EQ(Drawing("\xEF\xBB\xBF" + svg("<rect width='4' height='4'/>")).width(), 1000.0);
}

void testReferences()
{
  const std::string picture = "data:image/png;base64," + encodeBase64(png(4, 4));
  for (const std::string& good : {std::string("<use href=\"#a\"/>"), "<image href='" + picture + "'/>", std::string("<use xlink:href='#a&amp;b'/>"), std::string("<text>href=\"a\"</text>")})
    CHECK_EQ(problem(svg(good)), "");
  for (const char* bad : {"<image href=\"C:/Windows/win.ini\"/>", "<image xlink:href=\"//server/share/a.png\"/>", "<image href = \"\\\\server\\a\"/>", "<image href=\"&#47;&#47;server/a\"/>",
                          "<image\nhref\n=\n\"file:///etc/passwd\"/>", "<image href='https://example.com/a.png'/>", "<image href='#a'/>", "<image href=''/>",
                          // The library only knows it in lower case, and opens a file with this name.
                          "<image href='DATA:image/png;base64,AA'/>", "<image href=' data:image/png;base64,AA'/>", "<image href='a.png' xlink:href='data:,'/>",
                          "<use href='#/../../a'/>", "<use href='#\\\\server\\a'/>", "<use href='#&#x2F;a'/>", "<use href='a.svg#a'/>", "<linearGradient xlink:href='//server/a#b'/>",
                          // Not in a comment, a skipped element or a document type, whatever it looks like.
                          "<!-- --><image href='a.png'/>", "<!-- <a b='--><image href='a.png'/>", "<foo><bar/></foo><image href='a.png'/>", "<foo a='/>'/><image href='a.png'/>",
                          "<!DOCTYPE ][>]><image href='a.png'/>", "<?x ?><image href='a.png'/>", "<style><![CDATA[ <a> ]]></style><image href='a.png'/>"})
    CHECK_EQ(problem(svg(bad)), "The drawing uses other files.");
  // Nothing of these is skipped by the library.
  for (const char* unreadable : {"<image HREF=a.png/>", "<g>", "</g>", "<g></a>", "<g a/>", "<g a=b/>", "<!-- ", "<![CDATA[ ", "<!x>", "< g/>", "<g id='a' id='b'/>", "<g id='&a;'/>", "<g id='&#xffffffff;'/>",
                                 // The library does not come back from a comment without an end.
                                 "<g style='a/*'/>", "<style>a/*</style>"})
    CHECK_EQ(problem(svg(unreadable)), "The drawing cannot be read.");
  for (const char* unreadable : {"", "<g/>", "<svg/><svg/>", "text<svg/>", "<svg/>text", "<!DOCTYPE [>"})
    CHECK_EQ(problem(unreadable), "The drawing cannot be read.");

  const auto with = [](const std::string& image, int count) { return problem(svg(repeat("<image href='data:;base64," + encodeBase64(image) + "'/>", count))); };
  CHECK_EQ(with(png(4000, 4000), 1), "");
  CHECK_EQ(with(png(4001, 4000), 1), "A picture in the drawing is too large.");
  CHECK_EQ(with(png(4000, 2001), 2), "The pictures in the drawing are too large.");
  CHECK_EQ(with(png(0, 10), 1), "A picture in the drawing is too large.");
  CHECK_EQ(with("BM" + std::string(60, 'a'), 1), "A picture in the drawing is not PNG, JPEG or GIF.");
  CHECK_EQ(problem(svg("<image id='i' href='data:;base64," + encodeBase64(png(2000, 2000)) + "'/>" + repeat("<use href='#i'/>", 4))), "The pictures in the drawing are too large.");
}

// Small files that would end the app or keep it busy for minutes.
void testHostileDrawings()
{
  CHECK_EQ(problem(svg(repeat("<g>", 99) + repeat("</g>", 99))), "");
  CHECK_EQ(problem(svg(repeat("<g>", 100) + repeat("</g>", 100))), "The drawing is nested too deep.");
  CHECK_EQ(problem(svg(repeat("<g>", 3000) + repeat("</g>", 3000))), "The drawing is nested too deep.");
  CHECK_EQ(problem(svg(repeat("<rect/>", 19999))), "");
  CHECK_EQ(problem(svg(repeat("<rect/>", 20000))), "The drawing has too many elements.");
  CHECK_EQ(problem(svg(repeat("<foo/>", 20000))), "The drawing has too many elements.");

  const std::string repeats = "The drawing repeats its parts too often.";
  // The library stops at a part of itself, but not at many parts of each other.
  CHECK_EQ(problem(svg("<g id='a'><use href='#b'/></g><g id='b'><use href='#a'/></g>")), "");
  std::string all;
  for (int i = 0; i < 12; ++i) {
    all += "<g id='a" + std::to_string(i) + "'>";
    for (int k = 0; k < 12; ++k)
      all += "<use href='#a" + std::to_string(k) + "'/>";
    all += "</g>";
  }
  CHECK_EQ(problem(svg(all)), repeats);
  CHECK_EQ(problem(svg("<use id='a' href='#a'/>")), "");
  for (const bool backwards : {false, true}) {
    std::string chain;
    for (int i = 1; i <= 20; ++i) {
      const std::string part = "<g id='a" + std::to_string(i) + "'>" + repeat("<use href='#a" + std::to_string(i - 1) + "'/>", 2) + "</g>";
      chain = backwards ? part + chain : chain + part;
    }
    CHECK_EQ(problem(svg("<g id='a0'><rect width='1' height='1'/></g>" + chain)), repeats);
  }
  // Text is copied as well.
  CHECK_EQ(problem(svg("<path id='a' d='" + std::string(500000, '1') + "'/>" + repeat("<use href='#a'/>", 100))), repeats);

  const auto style = [](const std::string& sheet) { return problem(svg("<style>" + sheet + "</style>")); };
  CHECK_EQ(style(".a, #b > g, rect:hover { fill: red } @media print { a { fill: url(#b) } }"), "");
  CHECK_EQ(style("a:not(" + repeat(":not(", 2000)), "The style sheet in the drawing is nested too deep.");
  for (const char* selector : {"g:first-of-type", "g ~ g", "g + g", "g:last-child", "@import x; g ~ g", "g{} @media{ a{} g+g"})
    CHECK_EQ(style(std::string(selector) + "{ fill: red }"), "The style sheet in the drawing uses a selector that cannot be used here.");
  CHECK_EQ(problem(svg("<style>" + repeat("a{}", 5000) + "</style>" + repeat("<rect/>", 19000))), "The style sheet in the drawing is too large.");

  const std::string levels = "The drawing uses masks or patterns in each other too often.";
  const auto chain = [](const std::string& part, const std::string& use, int count) {
    std::string out;
    for (int i = 0; i < count; ++i)
      out += "<" + part + " id='p" + std::to_string(i) + "' width='1' height='1'>" + repeat("<rect width='9' height='9' " + use + "='url(#p" + std::to_string(i + 1) + ")'/>", 10) + "</" + part + ">";
    return out + "<rect width='999' height='999' " + use + "='url(#p0)'/>";
  };
  for (const auto& [part, use] : {std::pair{"pattern", "fill"}, std::pair{"mask", "mask"}, std::pair{"clipPath", "clip-path"}, std::pair{"marker", "marker-mid"}}) {
    CHECK_EQ(cost(chain(part, use, 1500)), levels);
    CHECK_EQ(cost("<" + std::string(part) + " id='a'><path " + use + "=\" url ( '#a' ) \" d='M0 0'/></" + part + ">"), levels);
  }
  CHECK_EQ(cost("<style>*{mask:url(#a)}</style><mask id='a'><rect/></mask>"), levels);
  CHECK_EQ(cost(chain("pattern", "fill", 8)), "too long");
  std::string sizes;
  for (int i = 1; i < 1000; ++i)
    sizes += "<rect width='" + std::to_string(i) + "' height='1' fill='url(#m)'/>";
  CHECK_EQ(cost("<pattern id='m' width='1' height='1' patternContentUnits='objectBoundingBox'>" + repeat("<rect/>", 1000) + "</pattern>" + sizes), "The drawing takes too long to draw.");

  std::string crossing = "M0 0";
  for (int i = 0; i < 400; ++i)
    crossing += "L" + std::to_string(i) + (i % 2 ? " 0" : " 1000");
  for (const std::string& slow :
       {"<path d='" + crossing + "'/>", std::string("<path stroke='red' stroke-dasharray='.0001' d='M0 0L1000 0'/>"), repeat("<rect width='1000' height='1000' opacity='.5'/>", 200),
        "<mask id='m'><rect width='1000' height='1000'/></mask>" + repeat("<rect width='1000' height='1000' mask='url(#m)'/>", 200),
        "<linearGradient id='g'/>" + repeat("<rect width='1000' height='1000' fill='url(#g)'/>", 200),
        "<style>rect{fill:url(#p)}</style><pattern id='p' width='1' height='1' patternContentUnits='objectBoundingBox'>" + repeat("<circle r='1'/>", 2000) + "</pattern><rect width='1000' height='1000'/>"})
    CHECK_EQ(cost(slow), "too long");
  // Drawn on layers of their own, which are larger than they look: a line that
  // runs left or up takes the whole picture, and a pattern or mask has its own size.
  const auto line = [](const char* ends) { return repeat("<line " + std::string(ends) + " stroke='red' opacity='.5'/>", 40); };
  const std::string large = " maskUnits='userSpaceOnUse' patternUnits='userSpaceOnUse' width='3500' height='3500'>" + repeat("<rect width='3500' height='3500' opacity='.5'/>", 15);
  for (const std::string& slow :
       {line("x1='999' y1='999'"), line("x1='9' x2='999' y1='999'"), line("x1='99%' y1='9'"), line("x2='999' y2='999'"),
        "<pattern id='a'" + large + "</pattern><rect width='999' height='999' fill='url(#a)'/>", "<mask id='a'" + large + "</mask><rect width='3500' height='3500' mask='url(#a)'/>"})
    CHECK_EQ(cost(slow), "too long");
  CHECK_EQ(cost("<line x1='18' y1='6' x2='6' y2='18' stroke='red'/><line x1='6' y1='6' x2='18' y2='18' stroke='red'/>", 1), "");
  // One tile of this takes 900 million pixels.
  CHECK_EQ(cost("<pattern id='p' patternUnits='userSpaceOnUse' width='15000' height='15000'><rect/></pattern><rect width='9' height='9' fill='url(#p)'/>"), "The drawing is too large in parts.");
}

// Text that was cut, repeated and mixed up. Whatever is accepted has to be safe to
// read and to measure.
void testMixedDrawings()
{
  const std::string picture = encodeBase64(png(4, 4));
  const std::string parts[] = {"<g>", "</g>", "<g id='a'>", "<use href='#a'/>", "<use id='b' href='#c'/>", "<use id='c' href='#b'/>", "<rect width='9' height='9' fill='url(#p)'/>",
                               "<pattern id='p' width='3' height='3'>", "</pattern>", "<mask id='m'>", "</mask>", "<path mask='url(#m)' d='M0 0L9 9z'/>", "<style>", "</style>", "g{fill:red}",
                               "a:not(b){mask:url(#m)}", "<!--", "-->", "<![CDATA[", "]]>", "<foo>", "</foo>", "<foo/>", "<text>", "</text>", "&amp;", "&#x41;", "'", "\"", "<", ">", "/", "text ",
                               "<image href='data:;base64," + picture + "'/>", "<symbol id='s' viewBox='0 0 2 2'>", "</symbol>", "<use href='#s' width='4'/>", "<marker id='k'>", "</marker>",
                               "<polyline marker-mid='url(#k)' points='1 1 2 2 3 1'/>", "<!DOCTYPE [", "]>", "<?xml ?>"};
  unsigned random = 12345;
  const auto next = [&](size_t below) { return (random = random * 1103515245 + 12345) / 65536 % below; };
  int accepted = 0;
  for (int round = 0; round < 20000; ++round) {
    std::string text;
    for (size_t i = 2 + next(10); i > 0; --i)
      text += parts[next(std::size(parts))];
    if (problem(svg(text)).empty()) {
      ++accepted;
      cost(text);
    }
  }
  CHECK(accepted > 100);
}

// What all pictures and drawings of one theme may use together.
void testPictureLimits(const std::filesystem::path& folder)
{
  const ThemeStore store(folder / "Themes", "0.2.0");
  const std::map<std::string, std::string> none;
  int number = 0;
  std::unique_ptr<ThemeFiles> files;
  const auto start = [&] { files = std::make_unique<ThemeFiles>(&store, nullptr, none, folder / ("stage" + std::to_string(++number)), 1.f); };
  const auto result = [&](const std::function<void()>& use) -> std::string {
    try {
      use();
      return "";
    } catch (const css::Unsupported& error) {
      return error.what();
    }
  };
  // The end makes them different files.
  const auto picture = [&](const std::string& bytes, PictureSize size = {}) { return result([&] { files->picture("data:;base64," + encodeBase64(bytes + std::to_string(++number)), size); }); };
  const auto icon = [&](const std::string& bytes) { return result([&] { files->icon("video", "data:;base64," + encodeBase64(bytes)); }); };

  start();
  CHECK_EQ(picture(png(60000, 60000)), "The picture has too many pixels.");
  CHECK_EQ(picture("\x89PNG\r\n\x1a\n"), "The picture cannot be read.");
  CHECK_EQ(picture(bytes({0xFF, 0xD8, 0xFF})), "The picture cannot be read.");
  for (int i = 0; i < 4; ++i)
    CHECK_EQ(picture(png(4000, 4000)), "");
  CHECK_EQ(picture(png(100, 100)), "The pictures of the theme have too many pixels together.");

  start();
  CHECK_EQ(icon(png(60000, 60000)), "A picture in the drawing is too large.");
  CHECK_EQ(icon(svg(repeat("<g>", 3000) + repeat("</g>", 3000))), "The drawing is nested too deep.");
  CHECK_EQ(icon(svg(repeat("<rect width='1000' height='1000' opacity='.5'/>", 1000))), "The drawing takes too long to draw.");
  CHECK_EQ(icon(png(64, 64)), "");
  for (int i = 0; i < 4; ++i)
    CHECK_EQ(icon(png(4000, 3999 - i)), "");
  CHECK_EQ(icon(png(4000, 3000)), "The pictures of the theme have too many pixels together.");

  // Changing options asks for the same icons again and again.
  start();
  const std::string slow = "data:;base64," + encodeBase64(svg(repeat("<rect width='1000' height='1000' opacity='.5'/>", 100)));
  for (int i = 0; i < 1000; ++i) {
    files->forgetIcons();
    CHECK_EQ(result([&] { files->icon("video", slow); }), "");
  }
  CHECK_EQ(files->icons().size(), size_t{1});
  CHECK(!files->exhausted());

  // Fonts stay in memory until the app ends. These are none, but look like some.
  start();
  std::string refused;
  for (int i = 0; i < 40; ++i)
    refused = result([&] { files->fontFace("data:;base64," + encodeBase64("wOFF" + std::to_string(i)), "A", "", ""); });
  CHECK_EQ(refused, "The theme uses too many fonts.");
  CHECK(files->exhausted());
  start();
  for (int i = 0; i < 4; ++i)
    refused = result([&] { files->fontFace("data:;base64," + encodeBase64("wOFF" + std::to_string(i) + std::string(9 * 1024 * 1024, ' ')), "A", "", ""); });
  CHECK_EQ(refused, "The theme uses too many fonts.");

  // Drawings behind an element get smaller when the time runs out, and are left
  // out in the end.
  start();
  std::vector<int> sides;
  std::string last;
  const auto side = [&] {
    std::ifstream in(files->stage() / "theme" / (std::to_string(sides.size()) + ".png"), std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return static_cast<int>(std::lround(std::sqrt(static_cast<double>(pixelCount(text.str())))));
  };
  const std::string layers = svg(repeat("<rect width='1000' height='1000' opacity='.5'/>", 15)) + "<!--";
  for (int i = 0; i < 100 && last.empty(); ++i) {
    last = result([&] { files->picture("data:;base64," + encodeBase64(layers + std::to_string(i) + "-->"), {0, 0, true}); });
    if (last.empty())
      sides.push_back(side());
  }
  CHECK_EQ(last, "The drawing takes too long to draw.");
  CHECK(sides.size() > 2 && sides.size() < 100 && sides.front() >= 1000 && sides.back() == 512 && std::is_sorted(sides.rbegin(), sides.rend()));
}

} // namespace

void themetest::testSvg()
{
  const shardtest::TempDir temp;
  testPictureLimits(temp.path);
  testPixelCount();
  testOrdinaryDrawings();
  testReferences();
  testHostileDrawings();
  testMixedDrawings();
}
