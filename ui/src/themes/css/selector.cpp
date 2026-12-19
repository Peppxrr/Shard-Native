#include "themes/css/selector.h"

#include "themes/css/syntax.h"
#include "themes/css/value.h"

#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <map>

namespace shard::ui::themes::css {

namespace {

constexpr size_t kMaxSelectors = 256; // that one can stand for
constexpr size_t kMaxText = 64 * 1024; // of a whole list
constexpr const char* kTooMany = "The selector stands for too many others.";

struct Compound {
  char combinator = ' '; // before it
  std::vector<std::string> parts; // "button", ".btn", "[a=\"b\"]", ":hover"
};
using Complex = std::vector<Compound>;

struct Alias {
  std::string_view from;
  std::vector<std::string> to; // a space between the parts of one element
};

// Elements, classes and attributes that have another name here. Everything else
// is the same in both, or is gone and matches nothing.
constexpr const char* kPlaceholder = "\x01"; // a part that parseList() fills

const std::vector<Alias> kAliases = {
    {":root", {"body"}},
    {"html", {"body"}},
    {"svg", {"shard-icon"}},
    {"select", {"shard-select"}},
    {"img", {"img", "shard-image"}},
    {"[type=\"range\"]", {"shard-slider"}},
    {"[type=\"checkbox\"]", {"shard-switch"}},
    {":disabled", {"[disabled]"}},
    {":enabled", {":not([disabled])"}},
    {":focus-within", {":focus"}}, // RmlUi focuses the whole chain
    {".app", {"[data-shard-component=\"app\"]"}},
    {".app__bar", {"[data-shard-slot=\"titlebar\"]"}},
    {".app__main", {"[data-shard-slot=\"content\"]"}},
    {".app__status", {"[data-shard-slot=\"statusbar\"]"}},
    {".card", {"[data-shard-component=\"card\"]"}},
    {".card__head", {"[data-shard-slot=\"card-header\"]"}},
    {".card__body", {"[data-shard-slot=\"card-body\"]"}},
    {".settings", {"[data-shard-page=\"settings\"]"}},
    {".settings__nav", {"[data-shard-slot=\"settings-navigation\"]"}},
    {".settings__content", {"[data-shard-slot=\"settings-content\"]"}},
    {".capture", {"[data-shard-page=\"capture\"]"}},
    {".capture__hero", {"[data-shard-component=\"capture-hero\"]"}},
    {".capture__title", {"h1 .ellipsis"}},
    {".capture__subject", {".session__line"}},
    {".library", {"[data-shard-page=\"library\"]"}},
    {".grid", {"[data-shard-slot=\"clip-grid\"]"}},
    {".games", {"[data-shard-page=\"games\"]"}},
    {".games__row", {"[data-shard-component=\"game\"]"}},
    {".editor", {"[data-shard-page=\"editor\"]"}},
    {".timeline", {"[data-shard-component=\"timeline\"]"}},
    {".window-control", {"[data-window-button]"}},
    {".window-control--close", {"[data-window-button=\"close\"]"}},
    {".meter", {"shard-meter"}},
    {".seg", {"shard-segmented"}},
    {".select", {"shard-select"}},
    {".search", {"shard-search"}},
    {".input", {"input .text", "input .password", ".field__box"}},
    {".toolbar", {"[data-shard-slot=\"toolbar\"]"}},
    {".badge", {".clip__badge"}},
    {"::-webkit-scrollbar", {"scrollbarvertical", "scrollbarhorizontal"}},
    {"::-webkit-scrollbar-thumb", {"sliderbar"}},
    {"::-webkit-scrollbar-track", {"slidertrack"}},
    {"::selection", {"selection"}},
    {"::placeholder", {":placeholder-shown"}},
};

// What the old app had and this one has no counterpart for.
constexpr std::pair<std::string_view, const char*> kGone[] = {
    {".chip", "This app has no chips. What is captured is shown as text."},
    {".card__foot", "Cards have no footer in this app."},
    {"[data-shard-slot=\"card-footer\"]", "Cards have no footer in this app."},
    {"[data-shard-slot=\"console-pagination\"]", "The console loads older lines while you scroll."},
    {"[data-shard-slot=\"settings-navigation-divider\"]", "The search is in the title bar, so nothing divides it from the sections."},
};

// By name, with each of them taken apart.
const std::vector<std::vector<std::string>>* findAlias(const std::string& part)
{
  static const auto table = [] {
    std::map<std::string_view, std::vector<std::vector<std::string>>> out;
    for (const Alias& alias : kAliases)
      for (const std::string& to : alias.to)
        out[alias.from].push_back(split(to, ' '));
    return out;
  }();
  const auto found = table.find(part);
  return found == table.end() ? nullptr : &found->second;
}

bool isTag(const std::string& part) { return !part.empty() && (isNameCharacter(part[0]) || part[0] == '*'); }

// "[ data-x = y ]" as "[data-x="y"]".
std::string normalizeAttribute(std::string_view text, std::string& error)
{
  const std::string inside = trim(groupContents(text, 0));
  const size_t equals = inside.find('=');
  if (equals == std::string::npos)
    return "[" + lower(inside) + "]";
  size_t name = equals;
  if (name > 0 && std::string_view("~|^$*").find(inside[name - 1]) != std::string_view::npos)
    --name;
  const std::string value = trim(std::string_view(inside).substr(equals + 1));
  const bool quoted = !value.empty() && (value[0] == '"' || value[0] == '\'');
  if (quoted ? skipGroup(value, 0) != value.size() : value.find(' ') != std::string::npos)
    error = "Matching attributes without regard to case is not available.";
  return "[" + lower(trim(std::string_view(inside).substr(0, name))) + inside.substr(name, equals + 1 - name) + quote(unquote(value)) + "]";
}

std::vector<Complex> parseList(std::string_view css, std::string& error, int depth, Work& work);
std::vector<Selector> mapList(std::string_view css, int depth, Work& work);

// ":not(.a, .b)" is fine in RCSS too, but what is inside needs the same mapping.
std::string join(const Complex& complex);

Complex parseComplex(std::string_view css, std::vector<std::vector<Complex>>& groups, std::string& error, int depth, Work& work)
{
  work.spend(css.size() + 64);
  Complex out(1);
  size_t i = 0;
  const auto name = [&](size_t from) {
    size_t end = from;
    while (end < css.size() && (isNameCharacter(css[end]) || css[end] == '\\'))
      end += css[end] == '\\' ? 2 : 1;
    return std::min(end, css.size());
  };
  while (i < css.size() && error.empty()) {
    const char c = css[i];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '>' || c == '+' || c == '~') {
      char combinator = ' ';
      for (; i < css.size() && std::string_view(" \t\r\n>+~").find(css[i]) != std::string_view::npos; ++i)
        if (css[i] == '>' || css[i] == '+' || css[i] == '~')
          combinator = css[i];
      if (out.back().parts.empty())
        out.back().combinator = combinator; // "> .a" of a nested rule
      else if (i < css.size())
        out.push_back({combinator, {}});
      continue;
    }
    std::vector<std::string>& parts = out.back().parts;
    if (c == '[') {
      const size_t end = skipGroup(css, i);
      parts.push_back(normalizeAttribute(css.substr(i, end - i), error));
      i = end;
    } else if (c == '.' || c == '#') {
      const size_t end = name(i + 1);
      parts.emplace_back(css.substr(i, end - i));
      i = end;
    } else if (c == ':') {
      const size_t end = name(i + (css.substr(i, 2) == "::" ? 2 : 1));
      std::string part = lower(css.substr(i, end - i));
      i = end;
      if (part == ":before" || part == ":after")
        part = ":" + part;
      if (i < css.size() && css[i] == '(') {
        const std::string_view inside = groupContents(css, i);
        i = skipGroup(css, i);
        if (depth > 4) {
          error = "The selector is nested too deeply.";
          continue;
        }
        if (part == ":is" || part == ":where" || part == ":matches" || part == ":-webkit-any") {
          parts.push_back(kPlaceholder + std::to_string(groups.size()));
          std::vector<Complex> choices = parseList(inside, error, depth + 1, work);
          for (const Complex& choice : choices)
            if (choice.size() != 1)
              error = "Only simple selectors can be used in " + part + "().";
          groups.push_back(std::move(choices));
          continue;
        }
        if (part == ":not") {
          std::string list;
          for (const Selector& inner : mapList(inside, depth + 1, work)) {
            if (!inner.error.empty())
              error = inner.error;
            list += (list.empty() ? "" : ", ") + inner.rcss;
          }
          parts.push_back(":not(" + list + ")");
          continue;
        }
        part += "(" + lower(trim(inside)) + ")";
        if (!part.starts_with(":nth-") || part.find(" of ") != std::string::npos)
          error = part + " is not available.";
      }
      parts.push_back(std::move(part));
    } else if (c == '*') {
      parts.emplace_back("*");
      ++i;
    } else if (isNameCharacter(c)) {
      const size_t end = name(i);
      parts.push_back(lower(css.substr(i, end - i)));
      i = end;
    } else {
      error = "The selector cannot be read.";
    }
  }
  if (error.empty() && out.back().parts.empty())
    error = "The selector cannot be read.";
  return out;
}

// Replaces one part of a compound by each of several, for every selector.
std::vector<Complex> substitute(const std::vector<Complex>& in, size_t compound, size_t part, const std::vector<std::vector<std::string>>& choices, std::string& error, Work& work)
{
  if (in.size() * choices.size() > kMaxSelectors) {
    error = kTooMany;
    return {};
  }
  std::vector<Complex> out;
  for (const Complex& complex : in)
    for (const auto& choice : choices) {
      Complex copy = complex;
      auto& parts = copy[compound].parts;
      parts.erase(parts.begin() + static_cast<std::ptrdiff_t>(part));
      parts.insert(parts.begin() + static_cast<std::ptrdiff_t>(part), choice.begin(), choice.end());
      for (const Compound& one : copy)
        for (const std::string& text : one.parts)
          work.spend(text.size() + 32);
      out.push_back(std::move(copy));
    }
  return out;
}

std::vector<Complex> parseList(std::string_view css, std::string& error, int depth, Work& work)
{
  std::vector<Complex> out;
  for (const std::string& part : split(css, ',')) {
    std::vector<std::vector<Complex>> groups;
    std::vector<Complex> expanded = {parseComplex(part, groups, error, depth, work)};
    // From the back, so that the places before stay where they are.
    const Complex shape = expanded[0];
    for (size_t c = shape.size(); c-- > 0;)
      for (size_t p = shape[c].parts.size(); p-- > 0 && error.empty();)
        if (shape[c].parts[p].starts_with(kPlaceholder)) {
          std::vector<std::vector<std::string>> choices;
          for (const Complex& choice : groups[static_cast<size_t>(std::atoi(shape[c].parts[p].c_str() + 1))])
            choices.push_back(choice[0].parts);
          expanded = substitute(expanded, c, p, choices, error, work);
        }
    if (error.empty() && out.size() + expanded.size() > kMaxSelectors)
      error = kTooMany;
    if (!error.empty())
      return {};
    out.insert(out.end(), std::make_move_iterator(expanded.begin()), std::make_move_iterator(expanded.end()));
  }
  return out;
}

// Both parts of an icon's name; empty if it is about something else.
std::vector<std::string> mapIconAttribute(const std::string& part)
{
  constexpr std::string_view kName = "[data-icon=\"";
  if (part == "[data-icon]")
    return {"shard-icon"};
  if (!part.starts_with(kName))
    return {};
  return {"shard-icon", "[name=\"" + iconFile(std::string_view(part).substr(kName.size(), part.size() - kName.size() - 2)) + "\"]"};
}

std::vector<Complex> rename(const Complex& source, std::string& error, Work& work)
{
  std::vector<Complex> out = {source};
  for (size_t c = 0; c < source.size(); ++c)
    for (size_t p = source[c].parts.size(); p-- > 0 && error.empty();) {
      const std::string& part = source[c].parts[p];
      if (auto icon = mapIconAttribute(part); !icon.empty())
        out = substitute(out, c, p, {std::move(icon)}, error, work);
      else if (const auto* choices = findAlias(part))
        out = substitute(out, c, p, *choices, error, work);
    }
  return out;
}

bool has(const Compound& compound, std::string_view part) { return std::find(compound.parts.begin(), compound.parts.end(), part) != compound.parts.end(); }

// One element name at most, and in front: "input" and "shard-slider" from
// input[type="range"] are one element here.
void settleTags(Compound& compound)
{
  std::string tag;
  std::vector<std::string> rest;
  for (const std::string& part : compound.parts) {
    if (!isTag(part))
      rest.push_back(part);
    else if (tag.empty() || tag == "*" || tag == "input" || tag == "button" || part == "shard-icon")
      tag = part;
  }
  compound.parts = std::move(rest);
  if (!tag.empty() && (tag != "*" || compound.parts.empty()))
    compound.parts.insert(compound.parts.begin(), tag);
}

void tidy(Complex& complex)
{
  for (size_t c = 0; c < complex.size(); ++c) {
    Compound& compound = complex[c];
    settleTags(compound);
    // The two layers of the window, where themes put their wallpaper, are
    // elements in shell.rml. No other element has any.
    if (has(compound, "body") || has(compound, "[data-shard-component=\"app\"]"))
      for (const char* layer : {"before", "after"})
        if (std::erase(compound.parts, std::string("::") + layer) > 0) {
          complex.insert(complex.begin() + static_cast<std::ptrdiff_t>(c) + 1, Compound{' ', {std::string(".backdrop--") + layer}});
          return tidy(complex);
        }
    // Scroll bars and text selections are elements inside of the element.
    if (!compound.parts.empty()) {
      const std::string& tag = compound.parts[0];
      const bool inside = tag.starts_with("scrollbar") || tag.starts_with("slider") || tag == "selection";
      if (inside && compound.parts.size() > 1) {
        Compound child{' ', {tag}};
        // "::-webkit-scrollbar-thumb:hover" is about the thumb.
        auto& rest = compound.parts;
        rest.erase(rest.begin());
        if (rest.size() == 1 && rest[0][0] == ':') {
          child.parts.push_back(rest[0]);
          compound = child;
        } else {
          complex.insert(complex.begin() + static_cast<std::ptrdiff_t>(++c), child);
        }
        continue;
      }
    }
    // Links to a page carry this attribute too; Theme API 1 means the main
    // navigation.
    for (const std::string& part : compound.parts)
      if (part.starts_with("[data-shard-nav") && !has(compound, ".nav__item")) {
        compound.parts.push_back(".nav__item");
        break;
      }
  }
  // "html body" is one element.
  while (complex.size() > 1 && has(complex[0], "body") && has(complex[1], "body")) {
    complex[0].parts.insert(complex[0].parts.end(), complex[1].parts.begin(), complex[1].parts.end());
    complex.erase(complex.begin() + 1);
    settleTags(complex[0]);
  }
  // The navigation and the window buttons used to be inside the title bar.
  for (size_t c = 0; c + 1 < complex.size(); ++c) {
    const Compound& next = complex[c + 1];
    const bool moved = has(next, "[data-shard-component=\"navigation\"]") || has(next, ".nav") || has(next, ".nav__item") || has(next, ".window-controls") ||
                       has(next, "[data-window-button]") || has(next, "[data-shard-slot=\"window-controls\"]");
    if (moved && complex[c].parts == std::vector<std::string>{"[data-shard-slot=\"titlebar\"]"}) {
      const char combinator = complex[c].combinator;
      complex.erase(complex.begin() + static_cast<std::ptrdiff_t>(c));
      complex[c].combinator = combinator;
      --c;
    }
  }
}

// "[data-shard-page="settings"]" -> "[data-page="settings"]", which <body> has
// while that page is open. Empty for anything else.
std::string pageOnBody(const Compound& compound)
{
  constexpr std::string_view kPage = "[data-shard-page=";
  return compound.parts.size() == 1 && compound.parts[0].starts_with(kPage) ? "[data-page=" + compound.parts[0].substr(kPage.size()) : "";
}

// Menus and dialogs were inside of their page in Theme API 1. Here they are in
// a layer of their own above all pages.
void liftFloating(Complex& complex)
{
  static constexpr std::string_view kFloating[] = {"[data-shard-component=\"select-menu\"]", "[data-shard-component=\"context-menu\"]", "[data-shard-component=\"modal\"]"};
  size_t page = 0;
  while (page < complex.size() && pageOnBody(complex[page]).empty())
    ++page;
  for (size_t c = page + 1; c < complex.size(); ++c)
    if (std::any_of(std::begin(kFloating), std::end(kFloating), [&](std::string_view part) { return has(complex[c], part); })) {
      Compound body = page > 0 && has(complex[0], "body") ? complex[0] : Compound{' ', {"body"}};
      body.parts.push_back(pageOnBody(complex[page]));
      complex.erase(complex.begin(), complex.begin() + static_cast<std::ptrdiff_t>(c));
      complex[0].combinator = ' ';
      complex.insert(complex.begin(), std::move(body));
      return;
    }
}

std::string join(const Complex& complex)
{
  std::string out;
  for (size_t c = 0; c < complex.size(); ++c) {
    if (c > 0)
      out += complex[c].combinator == ' ' ? std::string(" ") : std::string(" ") + complex[c].combinator + " ";
    for (const std::string& part : complex[c].parts)
      out += part;
  }
  return out;
}

std::string problem(const Complex& complex)
{
  static constexpr std::string_view kPseudo[] = {":hover", ":active", ":focus", ":focus-visible", ":checked", ":placeholder-shown", ":first-child", ":last-child",
                                                 ":only-child", ":first-of-type", ":last-of-type", ":only-of-type", ":empty"};
  for (const Compound& compound : complex)
    for (const std::string& part : compound.parts) {
      for (const auto& [gone, reason] : kGone)
        if (part == gone)
          return reason;
      if (part.starts_with("::"))
        return part + " exists only for the window here, as html::before or [data-shard-component=\"app\"]::before.";
      if (part[0] == ':' && !part.starts_with(":not(") && !part.starts_with(":nth-") && std::find(std::begin(kPseudo), std::end(kPseudo), part) == std::end(kPseudo))
        return part + " is not available.";
    }
  return {};
}

bool hasOne(const Compound& compound, std::initializer_list<std::string_view> parts)
{
  return std::any_of(parts.begin(), parts.end(), [&](std::string_view part) { return has(compound, part); });
}

Part partOf(const Compound& subject)
{
  if (hasOne(subject, {"[data-shard-component=\"timeline-segment\"]", "[data-shard-component=\"audio-clip\"]", "[data-shard-component=\"audio-track\"]",
                       "[data-shard-slot=\"timeline-audio-mix\"]", "[data-shard-slot=\"timeline-audio-only\"]", "[data-shard-slot=\"timeline-export-range\"]",
                       "[data-shard-slot=\"timeline-lag\"]", "[data-shard-slot=\"timeline-snap-guide\"]"}))
    return Part::Timeline;
  const bool window = hasOne(subject, {"body", ".nav", ".window-controls", "[data-window-button]", "[data-shard-component=\"app\"]", "[data-shard-component=\"navigation\"]",
                                       "[data-shard-slot=\"titlebar\"]", "[data-shard-slot=\"titlebar-drag\"]", "[data-shard-slot=\"content\"]",
                                       "[data-shard-slot=\"statusbar\"]", "[data-shard-slot=\"status-tools\"]", "[data-shard-slot=\"window-controls\"]"});
  return window || std::any_of(subject.parts.begin(), subject.parts.end(),
                               [](const std::string& part) { return part.starts_with("[data-shard-page") || part.starts_with("[data-window-button"); })
             ? Part::Window
             : Part::Normal;
}

std::vector<Selector> mapList(std::string_view css, int depth, Work& work)
{
  std::vector<Selector> out;
  size_t size = 0;
  for (const std::string& text : split(css, ',')) {
    const auto fail = [&](std::string error) {
      Selector failed;
      failed.rcss = text;
      failed.error = std::move(error);
      out.push_back(std::move(failed));
    };
    std::string error;
    const std::vector<Complex> list = parseList(text, error, depth, work);
    std::vector<Complex> renamed;
    for (const Complex& source : list) {
      auto names = error.empty() ? rename(source, error, work) : std::vector<Complex>();
      renamed.insert(renamed.end(), std::make_move_iterator(names.begin()), std::make_move_iterator(names.end()));
    }
    if (!error.empty()) {
      fail(std::move(error));
      continue;
    }
    for (Complex& complex : renamed) {
      work.spend(200 + complex.size() * complex.size());
      tidy(complex);
      liftFloating(complex);
      Selector selector;
      selector.rcss = join(complex);
      selector.error = problem(complex);
      for (const Compound& compound : complex)
        for (const std::string& part : compound.parts)
          selector.specificity += part[0] == '#' ? 100 : isTag(part) ? (part != "*") : 10;
      const Compound& subject = complex.back();
      selector.part = partOf(subject);
      if (selector.part == Part::Timeline && selector.error.empty() && hasOne(subject, {":hover", ":active", ":focus", ":focus-visible"}))
        selector.error = "The timeline draws this part, which does not know about the pointer.";
      selector.root = complex.size() == 1 && has(subject, "body");
      if (const std::string page = pageOnBody(subject); !page.empty() && (complex.size() == 1 || (complex.size() == 2 && has(complex[0], "body"))))
        selector.floating = (complex.size() == 2 ? join({complex[0]}) : "body") + page + " .overlays";
      for (const std::string& part : subject.parts) {
        if (!selector.root || part == "body")
          continue;
        const size_t equals = part.find("=\"");
        if (part[0] != '[' || (equals != std::string::npos && !isNameCharacter(part[equals - 1]))) {
          selector.root = false;
          selector.rootAttributes.clear();
        } else {
          selector.rootAttributes[part.substr(1, std::min(equals, part.size() - 1) - 1)] =
              equals == std::string::npos ? "*" : unquote(std::string_view(part).substr(equals + 1, part.size() - equals - 2));
        }
      }
      size += selector.rcss.size() + selector.floating.size();
      work.spend(8 * selector.rcss.size());
      if (size > kMaxText) {
        out.clear();
        fail(kTooMany);
        return out;
      }
      out.push_back(std::move(selector));
    }
  }
  return out;
}

} // namespace

std::vector<Selector> mapSelectors(std::string_view css, Work* work)
{
  Work own;
  return mapList(css, 0, work ? *work : own);
}

std::string iconFile(std::string_view name)
{
  static const std::map<std::string, std::string, std::less<>> table = {
      {"auto", "refresh-cw"}, {"capture", "video"}, {"chevron", "chevron-right"}, {"edit", "pencil"}, {"export", "export"}, {"folder-open", "folder"},
      {"gamepad", "box"}, {"games", "box"}, {"gear", "settings"}, {"maximize-window", "window-maximize"}, {"minimize", "window-minimize"},
      {"record", "disc"}, {"redo", "rotate-cw"}, {"refresh", "refresh-cw"}, {"restore", "window-restore"}, {"scissor", "scissors"},
      {"screen", "monitor"}, {"speaker", "volume-2"}, {"star2", "star-filled"}, {"trash", "trash-2"}, {"undo", "rotate-ccw"},
      {"volume", "volume-2"}, {"volume-off", "volume-x"},
      // The old app had buttons with these.
      {"back", ""}, {"bell-off", ""}, {"clock", ""}, {"fit", ""}, {"overlay", ""},
  };
  const auto found = table.find(name);
  return found == table.end() ? std::string(name) : found->second;
}

std::string iconVariant(std::string_view file)
{
  return file == "film" ? "library" : file == "play" ? "play-filled" : file == "pause" ? "pause-filled" : "";
}

std::vector<std::string> mapMedia(std::string_view css, bool& matches)
{
  matches = false;
  std::vector<std::string> out;
  Scope scope;
  for (const std::string& query : split(lower(css), ',')) {
    std::vector<std::string> conditions;
    bool possible = true;
    bool negated = false, otherMedium = false;
    const auto words = split(query, ' ');
    for (size_t i = 0; i < words.size(); ++i) {
      const std::string& word = words[i];
      if (word == "and" || word == "only" || word == "screen" || word == "all")
        continue;
      if (word == "print" || word == "speech") {
        possible = otherMedium = negated;
        continue;
      }
      if (word == "not") {
        negated = true;
        continue;
      }
      if (word[0] != '(')
        throw Unsupported("The condition cannot be read.");
      const std::string inside = trim(groupContents(word, 0));
      // "(400px <= width < 900px)" is the same as two plain conditions.
      if (inside.find_first_of("<>") != std::string::npos) {
        std::string spaced;
        for (const char c : inside)
          spaced += c == '<' || c == '>' ? std::string(" ") + c : c == '=' ? std::string("= ") : std::string(1, c);
        std::vector<std::string> tokens = split(spaced, ' ');
        for (size_t t = 0; t + 1 < tokens.size(); ++t)
          if ((tokens[t] == "<" || tokens[t] == ">") && tokens[t + 1] == "=")
            tokens.erase(tokens.begin() + static_cast<std::ptrdiff_t>(t) + 1);
        for (std::string& token : tokens)
          token = token == "<=" ? "<" : token == ">=" ? ">" : token;
        if (tokens.size() != 3 && tokens.size() != 5)
          throw Unsupported("The condition cannot be read.");
        for (size_t t = 1; t < tokens.size(); t += 2) {
          const bool nameFirst = tokens[t - 1] == "width" || tokens[t - 1] == "height";
          const std::string& name = nameFirst ? tokens[t - 1] : tokens[t + 1];
          const std::string& size = nameFirst ? tokens[t + 1] : tokens[t - 1];
          if ((name != "width" && name != "height") || (tokens[t] != "<" && tokens[t] != ">"))
            throw Unsupported("The condition cannot be read.");
          const bool most = (tokens[t] == "<") == nameFirst;
          conditions.push_back(std::string("(") + (most ? "max-" : "min-") + name + ": " + convert(size, scope) + ")");
        }
        continue;
      }
      const size_t colon = inside.find(':');
      const std::string name = trim(std::string_view(inside).substr(0, colon));
      const std::string value = colon == std::string::npos ? "" : trim(std::string_view(inside).substr(colon + 1));
      if (name == "prefers-color-scheme") {
        possible = possible && value == "dark";
      } else if (name == "hover" || name == "any-hover" || name == "pointer" || name == "any-pointer") {
        possible = possible && (value.empty() || value == "hover" || value == "fine");
      } else if (name == "prefers-reduced-motion" || name == "prefers-contrast" || name == "forced-colors" || name == "prefers-reduced-transparency") {
        if (value != "no-preference" && value != "none")
          throw Unsupported(name + " is not available.");
      } else if (name == "width" || name == "height" || name == "min-width" || name == "max-width" || name == "min-height" || name == "max-height") {
        conditions.push_back("(" + name + ": " + convert(value, scope) + ")");
      } else if (name == "orientation" || name == "aspect-ratio" || name == "min-aspect-ratio" || name == "max-aspect-ratio") {
        conditions.push_back("(" + name + ": " + value + ")");
      } else {
        throw Unsupported(name + " is not available.");
      }
    }
    if (!possible || (negated && conditions.empty() && !otherMedium))
      continue;
    if (negated && conditions.size() > 1)
      throw Unsupported("\"not\" can only be used with one condition.");
    matches = true;
    std::string joined = negated && !conditions.empty() ? "not " : "";
    for (size_t i = 0; i < conditions.size(); ++i)
      joined += (i ? " and " : "") + conditions[i];
    out.push_back(std::move(joined));
  }
  return out;
}

} // namespace shard::ui::themes::css
