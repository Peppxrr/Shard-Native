#include "themes/css/value.h"

#include "themes/css/color.h"
#include "themes/css/syntax.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <optional>

namespace shard::ui::themes::css {

namespace {

constexpr int kMaxDepth = 24;
constexpr size_t kMaxLength = 64 * 1024; // variables that name each other twice grow fast

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

bool startsNumber(std::string_view text, size_t at)
{
  if (at < text.size() && (text[at] == '+' || text[at] == '-'))
    ++at;
  if (at < text.size() && text[at] == '.')
    ++at;
  return at < text.size() && isDigit(text[at]);
}

// Reads a number and its unit, which is "%" or letters.
struct Number {
  double value = 0;
  std::string unit;
};

Number readNumber(std::string_view text, size_t& at)
{
  size_t end = at;
  if (text[end] == '+' || text[end] == '-')
    ++end;
  while (end < text.size() && isDigit(text[end]))
    ++end;
  if (end + 1 < text.size() && text[end] == '.' && isDigit(text[end + 1]))
    for (++end; end < text.size() && isDigit(text[end]);)
      ++end;
  if (end < text.size() && (text[end] == 'e' || text[end] == 'E')) {
    size_t exponent = end + 1;
    if (exponent < text.size() && (text[exponent] == '+' || text[exponent] == '-'))
      ++exponent;
    if (exponent < text.size() && isDigit(text[exponent])) // else it is "em"
      for (end = exponent; end < text.size() && isDigit(text[end]);)
        ++end;
  }
  Number out;
  out.value = std::strtod(std::string(text.substr(at, end - at)).c_str(), nullptr);
  const size_t unit = end;
  if (end < text.size() && text[end] == '%')
    ++end;
  else
    while (end < text.size() && isNameCharacter(text[end]) && !isDigit(text[end]) && text[end] != '-')
      ++end;
  out.unit = lower(text.substr(unit, end - unit));
  at = end;
  return out;
}

std::string print(double value)
{
  char text[64];
  std::snprintf(text, sizeof(text), "%.4f", value);
  std::string out = text;
  out.erase(out.find_last_not_of('0') + 1);
  if (out.ends_with('.'))
    out.pop_back();
  return out == "-0" || out.empty() ? "0" : out;
}

// Lengths in dp: that is what a CSS pixel is. `rem` was the browser's 16px,
// which is not the font size of RmlUi's root.
Number normalize(Number in, const Scope& scope)
{
  struct Unit {
    std::string_view from, to;
    double factor;
  };
  static constexpr Unit kUnits[] = {
      {"px", "dp", 1},  {"rem", "dp", 16},        {"pt", "dp", 96.0 / 72}, {"pc", "dp", 16},  {"in", "dp", 96},   {"cm", "dp", 96 / 2.54},
      {"mm", "dp", 96 / 25.4}, {"q", "dp", 96 / 101.6}, {"ms", "s", 0.001}, {"turn", "deg", 360}, {"grad", "deg", 0.9}, {"rad", "deg", 180 / std::numbers::pi},
      {"svw", "vw", 1}, {"lvw", "vw", 1},         {"dvw", "vw", 1},        {"svh", "vh", 1},  {"lvh", "vh", 1},   {"dvh", "vh", 1},
      {"", "", 1},      {"%", "%", 1},            {"em", "em", 1},         {"vw", "vw", 1},   {"vh", "vh", 1},    {"deg", "deg", 1},
      {"s", "s", 1},    {"dp", "dp", 1},
  };
  for (const Unit& unit : kUnits)
    if (in.unit == unit.from)
      return {in.value * unit.factor, std::string(unit.to)};
  if (in.unit == "ch" || in.unit == "ex") {
    scope.approximate("\"" + in.unit + "\" is taken as half the font size.");
    return {in.value / 2, "em"};
  }
  throw Unsupported("The unit \"" + in.unit + "\" does not exist here.");
}

// --- calc() ------------------------------------------------------------------

using Terms = std::map<std::string, double>; // unit -> amount

class Calculator {
public:
  Calculator(std::string_view text, const Scope& scope, int depth) : text_(text), scope_(scope), depth_(depth) {}

  Number result()
  {
    const Terms terms = sum();
    space();
    if (at_ != text_.size())
      throw Unsupported("The calculation cannot be read.");
    return single(terms);
  }

private:
  static Number single(const Terms& terms)
  {
    Number out;
    bool found = false;
    for (const auto& [unit, value] : terms) {
      if (value == 0 && terms.size() > 1)
        continue;
      if (found)
        throw Unsupported("calc() cannot combine different units such as % and px.");
      out = {value, unit};
      found = true;
    }
    return found ? out : Number{0, terms.empty() ? "" : terms.rbegin()->first};
  }

  void space()
  {
    while (at_ < text_.size() && isSpace(text_[at_]))
      ++at_;
  }

  Terms sum()
  {
    Terms left = product();
    for (;;) {
      space();
      if (at_ >= text_.size() || (text_[at_] != '+' && text_[at_] != '-'))
        return left;
      const double sign = text_[at_++] == '+' ? 1 : -1;
      for (const auto& [unit, value] : product())
        left[unit] += sign * value;
    }
  }

  Terms product()
  {
    Terms left = atom();
    for (;;) {
      space();
      if (at_ >= text_.size() || (text_[at_] != '*' && text_[at_] != '/'))
        return left;
      const bool times = text_[at_++] == '*';
      Terms right = atom();
      const auto plain = [](const Terms& t) { return t.size() == 1 && t.begin()->first.empty(); };
      if (times && plain(left))
        std::swap(left, right);
      if (!plain(right) || (!times && right.begin()->second == 0))
        throw Unsupported("The calculation cannot be read.");
      for (auto& [unit, value] : left)
        value = times ? value * right.begin()->second : value / right.begin()->second;
    }
  }

  Terms atom()
  {
    space();
    if (startsNumber(text_, at_)) {
      const Number number = normalize(readNumber(text_, at_), scope_);
      return {{number.unit, number.value}};
    }
    const size_t start = at_;
    while (at_ < text_.size() && isNameCharacter(text_[at_]))
      ++at_;
    if (at_ >= text_.size() || text_[at_] != '(' || depth_ >= kMaxDepth)
      throw Unsupported("The calculation cannot be read.");
    const std::string name = lower(text_.substr(start, at_ - start));
    const std::string_view inside = groupContents(text_, at_);
    at_ = skipGroup(text_, at_);
    const Number number = name.empty() ? Calculator(inside, scope_, depth_ + 1).result() : call(name, inside, scope_, depth_ + 1);
    return {{number.unit, number.value}};
  }

public:
  static bool isFunction(std::string_view name) { return name == "calc" || name == "min" || name == "max" || name == "clamp"; }

  static Number call(const std::string& name, std::string_view arguments, const Scope& scope, int depth)
  {
    if (!isFunction(name))
      throw Unsupported(name + "() is not available.");
    std::vector<Number> values;
    for (const std::string& part : split(arguments, ','))
      values.push_back(Calculator(part, scope, depth).result());
    if (values.empty() || (name == "calc" && values.size() != 1) || (name == "clamp" && values.size() != 3))
      throw Unsupported("The calculation cannot be read.");
    for (const Number& value : values)
      if (value.unit != values[0].unit && value.value != 0)
        throw Unsupported(name + "() cannot compare different units such as vw and px.");
    if (name == "min" || name == "max") {
      const auto less = [](const Number& a, const Number& b) { return a.value < b.value; };
      return name == "min" ? *std::min_element(values.begin(), values.end(), less) : *std::max_element(values.begin(), values.end(), less);
    }
    if (name == "clamp")
      return {std::max(values[0].value, std::min(values[1].value, values[2].value)), values[0].unit};
    return values[0];
  }

private:
  std::string_view text_;
  const Scope& scope_;
  int depth_;
  size_t at_ = 0;
};

std::string printLength(const Number& number)
{
  // "0" alone is not a length everywhere in RCSS.
  return print(number.value) + number.unit;
}

// --- var() -------------------------------------------------------------------

struct Reference {
  std::string name;
  std::optional<std::string> fallback;
};

Reference readReference(std::string_view arguments)
{
  const size_t comma = arguments.find(',');
  Reference out{trim(arguments.substr(0, comma)), {}};
  if (comma != std::string_view::npos)
    out.fallback = trim(arguments.substr(comma + 1));
  return out;
}

// Calls `replace` with the arguments of each var() and puts its result there.
template <class F> std::string replaceReferences(std::string_view css, const Scope& scope, F&& replace)
{
  scope.spend(css.size() + 8);
  std::string out;
  size_t i = 0;
  while (i < css.size()) {
    if (css[i] == '"' || css[i] == '\'') {
      const size_t end = skipGroup(css, i);
      out += css.substr(i, end - i);
      i = end;
    } else if (lower(css.substr(i, 4)) == "var(" && (i == 0 || !isNameCharacter(css[i - 1]))) {
      const size_t end = skipGroup(css, i + 3);
      scope.spend(64);
      out += replace(groupContents(css, i + 3), css.substr(i, end - i));
      i = end;
    } else {
      out += css[i++];
    }
    if (out.size() > kMaxLength)
      throw Unsupported("The value is too long.");
  }
  return out;
}

std::string resolveDeep(std::string_view css, const Scope& scope, int depth)
{
  if (depth > kMaxDepth)
    throw Unsupported("The variables refer to each other.");
  return replaceReferences(css, scope, [&](std::string_view arguments, std::string_view) {
    const Reference reference = readReference(arguments);
    if (const std::string* value = scope.find(reference.name))
      return resolveDeep(*value, scope, depth + 1);
    if (reference.fallback)
      return resolveDeep(*reference.fallback, scope, depth + 1);
    if (scope.elsewhere && scope.elsewhere->count(reference.name))
      throw Unsupported(reference.name + " differs from place to place, so the value cannot be worked out in advance.");
    throw Unsupported(reference.name + " is not set.");
  });
}

// --- gradients ---------------------------------------------------------------

std::string convertDeep(std::string_view css, const Scope& scope, int depth);

std::string convertStop(const std::string& css, const Scope& scope)
{
  const auto words = split(css, ' ');
  if (words.empty())
    throw Unsupported("The gradient cannot be read.");
  // A position alone moves the middle between two colours.
  if (isLength(resolve(words[0], scope))) {
    scope.approximate("The gradient's midpoint is ignored.");
    return {};
  }
  const std::string plain = resolve(words[0], scope);
  if (!parseColor(plain))
    throw Unsupported("\"" + plain + "\" is not a colour the gradient can use.");
  std::string out = convert(words[0], scope);
  for (size_t i = 1; i < words.size() && i < 3; ++i)
    out += " " + convert(resolve(words[i], scope), scope);
  return out;
}

bool isShape(const std::string& words)
{
  for (const std::string& word : split(lower(words), ' '))
    if (word == "at" || word == "circle" || word == "ellipse" || word == "from" || word.starts_with("closest-") || word.starts_with("farthest-"))
      return true;
  return isLength(split(words + " x", ' ')[0]);
}

std::string convertShape(const std::string& css, const Scope& scope)
{
  std::string shape;
  std::vector<std::string> sizes, position;
  std::string from;
  auto words = split(lower(css), ' ');
  for (size_t i = 0; i < words.size(); ++i) {
    if (words[i] == "at") {
      position.assign(words.begin() + static_cast<std::ptrdiff_t>(i) + 1, words.end());
      break;
    }
    if (words[i] == "from" && i + 1 < words.size())
      from = convert(words[++i], scope);
    else if (words[i] == "circle" || words[i] == "ellipse")
      shape = words[i];
    else
      sizes.push_back(isLength(words[i]) ? convert(words[i], scope) : words[i]);
  }
  std::string out;
  if (!from.empty())
    out = "from " + from;
  else
    out = shape.empty() ? (sizes.size() == 1 && isLength(sizes[0]) ? "circle" : "ellipse") : shape;
  for (const std::string& size : sizes)
    out += " " + size;
  if (!position.empty()) {
    const auto [x, y] = convertPosition(position, scope);
    out += " at " + x + " " + y;
  }
  return out;
}

// --- everything else ---------------------------------------------------------

std::string convertCall(const std::string& name, std::string_view arguments, std::string_view whole, const Scope& scope, int depth)
{
  if (name == "var") {
    const Reference reference = readReference(arguments);
    const bool known = scope.find(reference.name) || (scope.elsewhere && scope.elsewhere->count(reference.name));
    if (scope.broken && scope.broken->count(reference.name)) {
      if (!reference.fallback)
        throw Unsupported(reference.name + " could not be translated.");
      return convertDeep(*reference.fallback, scope, depth + 1);
    }
    if (known)
      return "var(" + reference.name + (reference.fallback ? ", " + convertDeep(*reference.fallback, scope, depth + 1) : "") + ")";
    if (!reference.fallback)
      throw Unsupported(reference.name + " is not set.");
    return convertDeep(*reference.fallback, scope, depth + 1);
  }
  if (isColorFunction(name)) {
    const std::string plain = resolve(whole, scope);
    if (const auto color = parseColor(plain))
      return toHex(*color);
    throw Unsupported(lower(plain).find("currentcolor") != std::string::npos ? "currentColor cannot be used in a calculation." : "The colour cannot be read.");
  }
  if (Calculator::isFunction(name))
    return printLength(Calculator::call(name, resolve(arguments, scope), scope, depth + 1));
  if (isGradient(name))
    return convertGradient(whole, scope);
  // Transforms and filters. The others would need the browser.
  for (const std::string_view known :
       {"blur", "brightness", "contrast", "drop-shadow", "grayscale", "hue-rotate", "invert", "opacity", "saturate", "sepia", "matrix", "matrix3d",
        "perspective", "rotate", "rotate3d", "rotatex", "rotatey", "rotatez", "scale", "scale3d", "scalex", "scaley", "scalez", "skew", "skewx", "skewy",
        "translate", "translate3d", "translatex", "translatey", "translatez"})
    if (name == known)
      return std::string(whole.substr(0, name.size())) + "(" + convertDeep(arguments, scope, depth + 1) + ")";
  throw Unsupported(name + "() is not available.");
}

std::string convertDeep(std::string_view css, const Scope& scope, int depth)
{
  if (depth > kMaxDepth)
    throw Unsupported("The value is nested too deeply.");
  scope.spend(css.size() + 8);
  std::string out;
  size_t i = 0;
  while (i < css.size()) {
    const char c = css[i];
    const bool fresh = out.empty() || !isNameCharacter(out.back());
    if (isSpace(c)) {
      if (!out.empty() && out.back() != ' ' && out.back() != '(')
        out += ' ';
      ++i;
    } else if (c == '"' || c == '\'') {
      const size_t end = skipGroup(css, i);
      out += quote(unquote(css.substr(i, end - i)));
      i = end;
    } else if (c == '#' && fresh) {
      size_t end = i + 1;
      while (end < css.size() && isNameCharacter(css[end]))
        ++end;
      const auto color = parseColor(css.substr(i, end - i));
      if (!color)
        throw Unsupported("\"" + std::string(css.substr(i, end - i)) + "\" is not a colour.");
      out += toHex(*color);
      i = end;
    } else if (fresh && startsNumber(css, i)) {
      out += printLength(normalize(readNumber(css, i), scope));
    } else if (isNameCharacter(c)) {
      size_t end = i;
      while (end < css.size() && isNameCharacter(css[end]))
        ++end;
      const std::string_view word = css.substr(i, end - i);
      if (end < css.size() && css[end] == '(') {
        const size_t close = skipGroup(css, end);
        out += convertCall(lower(word), groupContents(css, end), css.substr(i, close - i), scope, depth);
        i = close;
        continue;
      }
      if (lower(word) == "currentcolor")
        throw Unsupported("currentColor is not available.");
      const auto color = parseColor(word);
      out += color ? toHex(*color) : std::string(word);
      i = end;
    } else {
      out += c;
      ++i;
    }
  }
  while (out.ends_with(' '))
    out.pop_back();
  return out;
}

} // namespace

const std::string* Scope::find(const std::string& name) const
{
  for (const Variables* variables : {own, root})
    if (variables)
      if (const auto it = variables->find(name); it != variables->end())
        return &it->second;
  return nullptr;
}

void Scope::approximate(std::string reason) const
{
  if (approximations)
    spend(approximations->size() * 4);
  if (approximations && std::find(approximations->begin(), approximations->end(), reason) == approximations->end())
    approximations->push_back(std::move(reason));
}

std::string resolve(std::string_view css, const Scope& scope)
{
  return resolveDeep(css, scope, 0);
}

std::string expand(std::string_view css, const Scope& scope)
{
  std::string text(css);
  for (int round = 0; round < kMaxDepth; ++round) {
    bool changed = false;
    text = replaceReferences(text, scope, [&](std::string_view arguments, std::string_view whole) {
      const Reference reference = readReference(arguments);
      const std::string* value = scope.find(reference.name);
      const std::string used = value ? *value : reference.fallback.value_or("");
      const auto call = asCall(trim(used));
      const bool several = split(used, ' ').size() > 1 || split(used, ',').size() > 1;
      const bool picture = call && (isGradient(call->name) || call->name == "url" || call->name == "var");
      if (used.empty() || (!several && !picture))
        return std::string(whole);
      changed = true;
      return used;
    });
    if (!changed)
      return text;
  }
  throw Unsupported("The variables refer to each other.");
}

std::string convert(std::string_view css, const Scope& scope)
{
  return convertDeep(css, scope, 0);
}

std::string substitute(std::string_view rcss, const Scope& scope)
{
  return replaceReferences(rcss, scope, [&](std::string_view, std::string_view whole) { return convertDeep(resolveDeep(whole, scope, 0), scope, 0); });
}

bool isGradient(std::string_view function)
{
  if (function.starts_with("repeating-"))
    function.remove_prefix(10);
  return function == "linear-gradient" || function == "radial-gradient" || function == "conic-gradient";
}

std::string convertGradient(std::string_view css, const Scope& scope)
{
  const auto call = asCall(trim(css));
  if (!call || !isGradient(call->name))
    throw Unsupported("The gradient cannot be read.");
  auto parts = split(call->arguments, ',');
  if (parts.empty())
    throw Unsupported("The gradient cannot be read.");

  std::string direction;
  std::string first = resolve(parts[0], scope);
  // "in oklab": which colours lie between two stops.
  if (const auto words = split(lower(first), ' '); !words.empty() && std::find(words.begin(), words.end(), "in") != words.end()) {
    scope.approximate("The gradient's colour space is ignored.");
    first = trim(first.substr(0, lower(first).find("in ")));
    if (first.empty())
      parts.erase(parts.begin());
  }
  if (!first.empty() && !parseColor(split(first, ' ')[0])) {
    if (call->name.ends_with("linear-gradient"))
      direction = lower(first).starts_with("to ") ? lower(first) : convert(first, scope);
    else if (isShape(first))
      direction = convertShape(first, scope);
    if (!direction.empty())
      parts.erase(parts.begin());
  }

  std::string out = call->name + "(" + direction;
  int stops = 0;
  for (const std::string& part : parts) {
    const std::string stop = convertStop(part, scope);
    if (stop.empty())
      continue;
    out += (stops++ || !direction.empty() ? ", " : "") + stop;
  }
  if (stops < 2)
    throw Unsupported("The gradient needs at least two colours.");
  return out + ")";
}

std::pair<std::string, std::string> convertPosition(const std::vector<std::string>& words, const Scope& scope)
{
  std::string x, y;
  for (size_t i = 0; i < words.size() && i < 4; ++i) {
    const std::string word = lower(words[i]);
    const bool horizontal = word == "left" || word == "right", vertical = word == "top" || word == "bottom";
    if (horizontal || vertical) {
      std::string& axis = horizontal ? x : y;
      const bool end = word == "right" || word == "bottom";
      axis = end ? "100%" : "0%";
      // "right 10%" counts from that edge.
      if (words.size() > 2 && i + 1 < words.size() && isLength(words[i + 1])) {
        const std::string offset = convert(words[++i], scope);
        if (!end)
          axis = offset;
        else if (offset.ends_with('%'))
          axis = print(100 - std::strtod(offset.c_str(), nullptr)) + "%";
        else if (std::strtod(offset.c_str(), nullptr) != 0)
          scope.approximate("The distance from the " + word + " edge is ignored.");
      }
    } else {
      std::string& axis = x.empty() ? x : y;
      axis = word == "center" ? "50%" : convert(words[i], scope);
    }
  }
  return {x.empty() ? "50%" : x, y.empty() ? "50%" : y};
}

std::string convertTiming(std::string_view css)
{
  const std::string text = lower(trim(css));
  if (text == "linear")
    return "linear-in-out";
  if (text == "ease")
    return "cubic-out";
  if (text == "ease-in" || text == "ease-out" || text == "ease-in-out")
    return "quadratic" + text.substr(4);
  const auto call = asCall(text);
  if (call && call->name == "cubic-bezier") {
    const auto points = split(call->arguments, ',');
    if (points.size() != 4)
      return {};
    double p[4];
    for (size_t i = 0; i < 4; ++i)
      p[i] = std::strtod(points[i].c_str(), nullptr);
    // Above the diagonal it starts fast, below it ends fast.
    const bool fastStart = p[1] >= p[0], slowEnd = p[3] >= p[2];
    return fastStart && slowEnd ? "cubic-out" : !fastStart && !slowEnd ? "cubic-in" : "cubic-in-out";
  }
  if (text == "step-start" || text == "step-end" || (call && (call->name == "steps" || call->name == "linear")))
    return "linear-in-out";
  return {};
}

bool isTime(std::string_view css)
{
  const std::string text = trim(css);
  size_t at = 0;
  if (!startsNumber(text, 0))
    return false;
  const Number number = readNumber(text, at);
  return at == text.size() && (number.unit == "s" || number.unit == "ms");
}

bool isLength(std::string_view css)
{
  const std::string text = trim(css);
  if (const auto call = asCall(text))
    return Calculator::isFunction(call->name);
  size_t at = 0;
  if (!startsNumber(text, 0))
    return false;
  const Number number = readNumber(text, at);
  return at == text.size() && (!number.unit.empty() || number.value == 0) && number.unit != "s" && number.unit != "ms" && number.unit != "deg";
}

} // namespace shard::ui::themes::css
