#include "themes/css/color.h"

#include "themes/css/syntax.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <numbers>
#include <vector>

namespace shard::ui::themes::css {

namespace {

// https://www.w3.org/TR/css-color-4/#named-colors
const std::map<std::string, unsigned, std::less<>>& names()
{
  static const std::map<std::string, unsigned, std::less<>> table = {
      {"aliceblue", 0xf0f8ff}, {"antiquewhite", 0xfaebd7}, {"aqua", 0x00ffff}, {"aquamarine", 0x7fffd4}, {"azure", 0xf0ffff},
      {"beige", 0xf5f5dc}, {"bisque", 0xffe4c4}, {"black", 0x000000}, {"blanchedalmond", 0xffebcd}, {"blue", 0x0000ff},
      {"blueviolet", 0x8a2be2}, {"brown", 0xa52a2a}, {"burlywood", 0xdeb887}, {"cadetblue", 0x5f9ea0}, {"chartreuse", 0x7fff00},
      {"chocolate", 0xd2691e}, {"coral", 0xff7f50}, {"cornflowerblue", 0x6495ed}, {"cornsilk", 0xfff8dc}, {"crimson", 0xdc143c},
      {"cyan", 0x00ffff}, {"darkblue", 0x00008b}, {"darkcyan", 0x008b8b}, {"darkgoldenrod", 0xb8860b}, {"darkgray", 0xa9a9a9},
      {"darkgreen", 0x006400}, {"darkgrey", 0xa9a9a9}, {"darkkhaki", 0xbdb76b}, {"darkmagenta", 0x8b008b}, {"darkolivegreen", 0x556b2f},
      {"darkorange", 0xff8c00}, {"darkorchid", 0x9932cc}, {"darkred", 0x8b0000}, {"darksalmon", 0xe9967a}, {"darkseagreen", 0x8fbc8f},
      {"darkslateblue", 0x483d8b}, {"darkslategray", 0x2f4f4f}, {"darkslategrey", 0x2f4f4f}, {"darkturquoise", 0x00ced1}, {"darkviolet", 0x9400d3},
      {"deeppink", 0xff1493}, {"deepskyblue", 0x00bfff}, {"dimgray", 0x696969}, {"dimgrey", 0x696969}, {"dodgerblue", 0x1e90ff},
      {"firebrick", 0xb22222}, {"floralwhite", 0xfffaf0}, {"forestgreen", 0x228b22}, {"fuchsia", 0xff00ff}, {"gainsboro", 0xdcdcdc},
      {"ghostwhite", 0xf8f8ff}, {"gold", 0xffd700}, {"goldenrod", 0xdaa520}, {"gray", 0x808080}, {"green", 0x008000},
      {"greenyellow", 0xadff2f}, {"grey", 0x808080}, {"honeydew", 0xf0fff0}, {"hotpink", 0xff69b4}, {"indianred", 0xcd5c5c},
      {"indigo", 0x4b0082}, {"ivory", 0xfffff0}, {"khaki", 0xf0e68c}, {"lavender", 0xe6e6fa}, {"lavenderblush", 0xfff0f5},
      {"lawngreen", 0x7cfc00}, {"lemonchiffon", 0xfffacd}, {"lightblue", 0xadd8e6}, {"lightcoral", 0xf08080}, {"lightcyan", 0xe0ffff},
      {"lightgoldenrodyellow", 0xfafad2}, {"lightgray", 0xd3d3d3}, {"lightgreen", 0x90ee90}, {"lightgrey", 0xd3d3d3}, {"lightpink", 0xffb6c1},
      {"lightsalmon", 0xffa07a}, {"lightseagreen", 0x20b2aa}, {"lightskyblue", 0x87cefa}, {"lightslategray", 0x778899}, {"lightslategrey", 0x778899},
      {"lightsteelblue", 0xb0c4de}, {"lightyellow", 0xffffe0}, {"lime", 0x00ff00}, {"limegreen", 0x32cd32}, {"linen", 0xfaf0e6},
      {"magenta", 0xff00ff}, {"maroon", 0x800000}, {"mediumaquamarine", 0x66cdaa}, {"mediumblue", 0x0000cd}, {"mediumorchid", 0xba55d3},
      {"mediumpurple", 0x9370db}, {"mediumseagreen", 0x3cb371}, {"mediumslateblue", 0x7b68ee}, {"mediumspringgreen", 0x00fa9a}, {"mediumturquoise", 0x48d1cc},
      {"mediumvioletred", 0xc71585}, {"midnightblue", 0x191970}, {"mintcream", 0xf5fffa}, {"mistyrose", 0xffe4e1}, {"moccasin", 0xffe4b5},
      {"navajowhite", 0xffdead}, {"navy", 0x000080}, {"oldlace", 0xfdf5e6}, {"olive", 0x808000}, {"olivedrab", 0x6b8e23},
      {"orange", 0xffa500}, {"orangered", 0xff4500}, {"orchid", 0xda70d6}, {"palegoldenrod", 0xeee8aa}, {"palegreen", 0x98fb98},
      {"paleturquoise", 0xafeeee}, {"palevioletred", 0xdb7093}, {"papayawhip", 0xffefd5}, {"peachpuff", 0xffdab9}, {"peru", 0xcd853f},
      {"pink", 0xffc0cb}, {"plum", 0xdda0dd}, {"powderblue", 0xb0e0e6}, {"purple", 0x800080}, {"rebeccapurple", 0x663399},
      {"red", 0xff0000}, {"rosybrown", 0xbc8f8f}, {"royalblue", 0x4169e1}, {"saddlebrown", 0x8b4513}, {"salmon", 0xfa8072},
      {"sandybrown", 0xf4a460}, {"seagreen", 0x2e8b57}, {"seashell", 0xfff5ee}, {"sienna", 0xa0522d}, {"silver", 0xc0c0c0},
      {"skyblue", 0x87ceeb}, {"slateblue", 0x6a5acd}, {"slategray", 0x708090}, {"slategrey", 0x708090}, {"snow", 0xfffafa},
      {"springgreen", 0x00ff7f}, {"steelblue", 0x4682b4}, {"tan", 0xd2b48c}, {"teal", 0x008080}, {"thistle", 0xd8bfd8},
      {"tomato", 0xff6347}, {"turquoise", 0x40e0d0}, {"violet", 0xee82ee}, {"wheat", 0xf5deb3}, {"white", 0xffffff},
      {"whitesmoke", 0xf5f5f5}, {"yellow", 0xffff00}, {"yellowgreen", 0x9acd32},
  };
  return table;
}

Color fromRgb(unsigned value, double alpha = 1)
{
  return {((value >> 16) & 255) / 255.0, ((value >> 8) & 255) / 255.0, (value & 255) / 255.0, alpha};
}

std::optional<Color> parseHex(std::string_view text)
{
  std::string digits;
  for (const char c : text) {
    if (!std::isxdigit(static_cast<unsigned char>(c)))
      return std::nullopt;
    digits += c;
    if (text.size() <= 4)
      digits += c;
  }
  if (digits.size() != 6 && digits.size() != 8)
    return std::nullopt;
  const double alpha = digits.size() == 8 ? std::stoi(digits.substr(6), nullptr, 16) / 255.0 : 1;
  return fromRgb(static_cast<unsigned>(std::stoul(digits.substr(0, 6), nullptr, 16)), alpha);
}

// A number, or a percentage of `whole`. Angles come out in degrees.
std::optional<double> parseChannel(const std::string& text, double whole)
{
  if (text == "none")
    return 0;
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (end == text.c_str())
    return std::nullopt;
  const std::string unit = lower(end);
  if (unit.empty() || unit == "deg")
    return value;
  if (unit == "%")
    return value / 100 * whole;
  if (unit == "turn")
    return value * 360;
  if (unit == "rad")
    return value * 180 / std::numbers::pi;
  if (unit == "grad")
    return value * 0.9;
  return std::nullopt;
}

Color fromHsl(double hue, double saturation, double lightness)
{
  hue = std::fmod(std::fmod(hue, 360) + 360, 360);
  const auto channel = [&](double n) {
    const double k = std::fmod(n + hue / 30, 12);
    return lightness - saturation * std::min(lightness, 1 - lightness) * std::max(-1.0, std::min({k - 3, 9 - k, 1.0}));
  };
  return {channel(0), channel(8), channel(4), 1};
}

double toLinear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }
double fromLinear(double c) { return std::clamp(c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055, 0.0, 1.0); }

// https://bottosson.github.io/posts/oklab/
using Lab = std::array<double, 3>;

Lab toOklab(const Color& c)
{
  const double r = toLinear(c.r), g = toLinear(c.g), b = toLinear(c.b);
  const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
  const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
  const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
  return {0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s, 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
          0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

Color fromOklab(const Lab& lab)
{
  const auto cube = [](double v) { return v * v * v; };
  const double l = cube(lab[0] + 0.3963377774 * lab[1] + 0.2158037573 * lab[2]);
  const double m = cube(lab[0] - 0.1055613458 * lab[1] - 0.0638541728 * lab[2]);
  const double s = cube(lab[0] - 0.0894841775 * lab[1] - 1.2914855480 * lab[2]);
  return {fromLinear(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s), fromLinear(-1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s),
          fromLinear(-0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s), 1};
}

std::optional<Color> parseNested(std::string_view text, int depth);

std::optional<Color> parseMix(const std::string& arguments, int depth)
{
  const auto parts = split(arguments, ',');
  if (parts.size() != 3)
    return std::nullopt;
  const auto space = split(lower(parts[0]), ' ');
  if (space.size() < 2 || space[0] != "in")
    return std::nullopt;

  Color colors[2];
  double shares[2] = {-1, -1};
  for (int i = 0; i < 2; ++i) {
    std::string color;
    for (const std::string& word : split(parts[static_cast<size_t>(i) + 1], ' ')) {
      if (word.ends_with('%'))
        shares[i] = std::strtod(word.c_str(), nullptr) / 100;
      else
        color = word;
    }
    const auto parsed = parseNested(color, depth + 1);
    if (!parsed)
      return std::nullopt;
    colors[i] = *parsed;
  }
  if (shares[0] < 0)
    shares[0] = shares[1] < 0 ? 0.5 : 1 - shares[1];
  if (shares[1] < 0)
    shares[1] = 1 - shares[0];
  const double sum = shares[0] + shares[1];
  if (!(sum > 0))
    return std::nullopt;
  const double p = shares[0] / sum, q = shares[1] / sum;

  const double alpha = colors[0].a * p + colors[1].a * q;
  Color out;
  if (alpha > 0) {
    // Mixed with the alpha multiplied in, so that transparent has no colour.
    const double wa = colors[0].a * p / alpha, wb = colors[1].a * q / alpha;
    if (space[1] == "srgb") {
      out = {colors[0].r * wa + colors[1].r * wb, colors[0].g * wa + colors[1].g * wb, colors[0].b * wa + colors[1].b * wb, 1};
    } else if (space[1] == "srgb-linear") {
      const auto mix = [&](double a, double b) { return fromLinear(toLinear(a) * wa + toLinear(b) * wb); };
      out = {mix(colors[0].r, colors[1].r), mix(colors[0].g, colors[1].g), mix(colors[0].b, colors[1].b), 1};
    } else {
      // The other spaces differ from this one by less than anyone would see in
      // a theme.
      const Lab a = toOklab(colors[0]), b = toOklab(colors[1]);
      out = fromOklab({a[0] * wa + b[0] * wb, a[1] * wa + b[1] * wb, a[2] * wa + b[2] * wb});
    }
  }
  out.a = alpha * std::min(1.0, sum);
  return out;
}

std::optional<Color> parseNested(std::string_view text, int depth)
{
  const std::string value = lower(trim(text));
  if (value.starts_with('#'))
    return parseHex(std::string_view(value).substr(1));
  if (value == "transparent")
    return Color{0, 0, 0, 0};
  if (const auto name = names().find(value); name != names().end())
    return fromRgb(name->second);
  const auto call = asCall(value);
  if (!call || !isColorFunction(call->name) || depth > 16)
    return std::nullopt;
  if (call->name == "color-mix")
    return parseMix(call->arguments, depth);

  // "255, 0, 0, .5" and "255 0 0 / 50%" mean the same.
  std::string spaced = call->arguments;
  for (char& c : spaced)
    if (c == ',' || c == '/')
      c = ' ';
  const auto parts = split(spaced, ' ');
  if (parts.size() != 3 && parts.size() != 4)
    return std::nullopt;
  const std::string& kind = call->name;
  const double whole[3] = {kind.starts_with("rgb") ? 255.0 : 1.0, kind.starts_with("rgb") ? 255.0 : kind.starts_with("ok") ? 0.4 : 1.0,
                           kind.starts_with("rgb") ? 255.0 : kind == "oklab" ? 0.4 : 1.0};
  double v[4] = {0, 0, 0, 1};
  for (size_t i = 0; i < parts.size(); ++i) {
    const auto channel = parseChannel(parts[i], i == 3 ? 1.0 : whole[i]);
    if (!channel)
      return std::nullopt;
    v[i] = *channel;
  }
  const auto unit = [](double x) { return std::clamp(x, 0.0, 1.0); };
  Color out;
  if (kind.starts_with("rgb")) {
    out = {unit(v[0] / 255), unit(v[1] / 255), unit(v[2] / 255), 1};
  } else if (kind.starts_with("hsl")) {
    out = fromHsl(v[0], unit(v[1]), unit(v[2]));
  } else if (kind == "hwb") {
    const double sum = v[1] + v[2], white = sum > 1 ? v[1] / sum : v[1], black = sum > 1 ? v[2] / sum : v[2];
    out = fromHsl(v[0], 1, 0.5);
    for (double* c : {&out.r, &out.g, &out.b})
      *c = *c * (1 - white - black) + white;
  } else if (kind == "oklab") {
    out = fromOklab({v[0], v[1], v[2]});
  } else {
    const double hue = v[2] * std::numbers::pi / 180;
    out = fromOklab({v[0], v[1] * std::cos(hue), v[1] * std::sin(hue)});
  }
  out.a = unit(v[3]);
  return out;
}

} // namespace

std::optional<Color> parseColor(std::string_view text) { return parseNested(text, 0); }

bool isColorFunction(std::string_view name)
{
  for (const std::string_view known : {"rgb", "rgba", "hsl", "hsla", "hwb", "oklab", "oklch", "color-mix"})
    if (name == known)
      return true;
  return false;
}

std::string toHex(const Color& color)
{
  const auto byte = [](double v) { return static_cast<int>(std::lround(std::clamp(v, 0.0, 1.0) * 255)); };
  char text[16];
  if (byte(color.a) == 255)
    std::snprintf(text, sizeof(text), "#%02x%02x%02x", byte(color.r), byte(color.g), byte(color.b));
  else
    std::snprintf(text, sizeof(text), "#%02x%02x%02x%02x", byte(color.r), byte(color.g), byte(color.b), byte(color.a));
  return text;
}

} // namespace shard::ui::themes::css
