#include "themes/svg/svg_scan.h"

#include "services/text.h"
#include "themes/css/value.h"
#include "themes/file_kind.h"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::themes {

namespace {

using css::Unsupported;

constexpr size_t kMaxNested = 100;
constexpr size_t kMaxElements = 20000;
// With the copies <use> makes.
constexpr size_t kMaxNestedCopies = 200;
constexpr size_t kMaxCopies = 50000;
constexpr size_t kMaxCopiedText = 16 * 1024 * 1024;
// A rule is tried on every element, and sets its values there.
constexpr size_t kMaxStyleWork = 200 * 1000 * 1000;
constexpr int kMaxStyleNested = 16;

[[noreturn]] void unreadable() { throw Unsupported("The drawing cannot be read."); }

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool isNameStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':'; }
bool isName(char c) { return isNameStart(c) || (c >= '0' && c <= '9') || c == '-' || c == '.'; }

// Elements the library does not know are skipped with everything in them.
constexpr std::string_view kKnown[] = {"a", "circle", "clipPath", "defs", "ellipse", "g", "image", "line", "linearGradient", "marker", "mask", "path", "pattern",
                                       "polygon", "polyline", "radialGradient", "rect", "stop", "style", "svg", "symbol", "text", "tspan", "use"};
constexpr std::string_view kCopied[] = {"a", "circle", "ellipse", "g", "image", "line", "path", "polygon", "polyline", "rect", "svg", "symbol", "text", "tspan", "use"};

struct Element {
  std::string_view name;
  std::string id;
  std::string target; // the id a href names
  size_t text = 0;    // bytes of the attributes and of the text in it
  uint64_t pixels = 0; // of a picture in it
  size_t depth = 0;
  int parent = -1;
  std::vector<int> children;
};

std::string decoded(std::string_view text)
{
  std::string out;
  while (!text.empty()) {
    if (text.front() != '&') {
      out += text.front();
      text.remove_prefix(1);
      continue;
    }
    const size_t end = text.find(';');
    if (end == std::string_view::npos)
      unreadable();
    const std::string_view entity = text.substr(1, end - 1);
    text.remove_prefix(end + 1);
    if (entity == "amp")
      out += '&';
    else if (entity == "lt")
      out += '<';
    else if (entity == "gt")
      out += '>';
    else if (entity == "quot")
      out += '"';
    else if (entity == "apos")
      out += '\'';
    else if (entity.starts_with('#')) {
      const bool hex = entity.substr(1).starts_with('x');
      const std::string digits(entity.substr(hex ? 2 : 1));
      if (digits.empty() || digits.size() > 7 || digits.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "0123456789") != std::string::npos)
        unreadable();
      services::appendCodePoint(out, static_cast<char32_t>(std::stoul(digits, nullptr, hex ? 16 : 10)));
    } else {
      unreadable();
    }
  }
  return out;
}

// The library never returns from a comment without an end.
std::string withoutComments(std::string text)
{
  for (size_t at = text.find("/*"); at != std::string::npos; at = text.find("/*", at)) {
    const size_t end = text.find("*/", at + 2);
    if (end == std::string::npos)
      unreadable();
    text.erase(at, end - at + 2);
  }
  return text;
}

// The text of all <style> elements.
void checkStyle(std::string_view style, size_t elements)
{
  if (style.size() * elements > kMaxStyleWork)
    throw Unsupported("The style sheet in the drawing is too large.");
  int nested = 0;
  for (const char c : style) {
    nested += c == '(' ? 1 : c == ')' ? -1 : 0;
    if (nested > kMaxStyleNested)
      throw Unsupported("The style sheet in the drawing is nested too deep.");
  }
  // Selectors that look at neighbours take very long in large drawings, and some
  // of them never end.
  while (!style.empty()) {
    const size_t open = style.find('{');
    const std::string_view selector = style.substr(0, open);
    if (open != std::string_view::npos &&
        (selector.find_first_of("+~") != std::string_view::npos || selector.find("-child") != std::string_view::npos || selector.find("-of-type") != std::string_view::npos))
      throw Unsupported("The style sheet in the drawing uses a selector that cannot be used here.");
    const size_t close = open == std::string_view::npos ? open : style.find('}', open);
    style.remove_prefix(close == std::string_view::npos ? style.size() : close + 1);
  }
}

// Reads the text the way the library does, and refuses where that would stop.
class Scan {
public:
  explicit Scan(std::string_view text) : rest_(text) {}

  std::vector<Element> run()
  {
    while (!rest_.empty()) {
      const std::string_view text = rest_.substr(0, rest_.find('<'));
      if (current_ < 0 && skipped_ == 0 && !std::all_of(text.begin(), text.end(), isSpace))
        unreadable();
      characters(text, false);
      rest_.remove_prefix(std::min(rest_.find('<'), rest_.size()));
      if (rest_.empty())
        break;
      rest_.remove_prefix(1);
      if (take("?")) {
        until("?>");
      } else if (take("!--")) {
        characters(until("-->"), false);
      } else if (take("![CDATA[")) {
        characters(until("]]>"), true);
      } else if (take("!DOCTYPE")) {
        doctype();
      } else if (take("/")) {
        close();
      } else {
        open();
      }
    }
    if (elements_.empty() || current_ >= 0 || skipped_ > 0)
      unreadable();
    checkStyle(style_, elements_.size());
    return std::move(elements_);
  }

private:
  bool take(std::string_view text)
  {
    if (!rest_.starts_with(text))
      return false;
    rest_.remove_prefix(text.size());
    return true;
  }

  std::string_view until(std::string_view end)
  {
    const size_t at = rest_.find(end);
    if (at == std::string_view::npos)
      unreadable();
    const std::string_view inside = rest_.substr(0, at);
    rest_.remove_prefix(at + end.size());
    return inside;
  }

  void spaces()
  {
    while (!rest_.empty() && isSpace(rest_.front()))
      rest_.remove_prefix(1);
  }

  std::string_view name()
  {
    size_t length = 0;
    while (length < rest_.size() && (length ? isName(rest_[length]) : isNameStart(rest_[length])))
      ++length;
    const std::string_view name = rest_.substr(0, length);
    rest_.remove_prefix(length);
    return name;
  }

  void doctype()
  {
    for (int nested = 0; !rest_.empty(); rest_.remove_prefix(1)) {
      if (rest_.front() == '>' && nested == 0) {
        rest_.remove_prefix(1);
        return;
      }
      nested += rest_.front() == '[' ? 1 : rest_.front() == ']' && nested > 0 ? -1 : 0;
    }
    unreadable();
  }

  // Text counts inside of text and style elements, even when it is in a comment.
  void characters(std::string_view text, bool asIs)
  {
    if (text.empty() || current_ < 0 || skipped_ > 0)
      return;
    Element& element = elements_[static_cast<size_t>(current_)];
    element.text += text.size();
    if (element.name == "style")
      style_ += withoutComments(asIs ? std::string(text) : decoded(text));
  }

  void close()
  {
    const std::string_view closed = name();
    if (skipped_ > 0) {
      --skipped_;
    } else {
      if (current_ < 0 || closed != elements_[static_cast<size_t>(current_)].name)
        unreadable();
      current_ = elements_[static_cast<size_t>(current_)].parent;
    }
    spaces();
    if (!take(">"))
      unreadable();
  }

  void open()
  {
    const std::string_view opened = name();
    if (opened.empty())
      unreadable();
    if (++count_ > kMaxElements)
      throw Unsupported("The drawing has too many elements.");
    const bool known = skipped_ == 0 && std::find(std::begin(kKnown), std::end(kKnown), opened) != std::end(kKnown);
    Element element;
    element.name = opened;
    element.parent = current_;
    element.depth = current_ < 0 ? 1 : elements_[static_cast<size_t>(current_)].depth + 1;
    if (known && current_ < 0 && (!elements_.empty() || opened != "svg"))
      unreadable();
    if (element.depth > kMaxNested)
      throw Unsupported("The drawing is nested too deep.");

    for (spaces(); !rest_.empty() && isNameStart(rest_.front()); spaces())
      attribute(element, known);
    const bool empty = take("/");
    if (!take(">"))
      unreadable();
    if (!known) {
      skipped_ += empty ? 0 : 1;
      return;
    }
    const int index = static_cast<int>(elements_.size());
    if (current_ >= 0)
      elements_[static_cast<size_t>(current_)].children.push_back(index);
    elements_.push_back(std::move(element));
    if (!empty)
      current_ = index;
  }

  void attribute(Element& element, bool known)
  {
    const std::string_view attribute = name();
    spaces();
    if (!take("="))
      unreadable();
    spaces();
    if (!rest_.starts_with('"') && !rest_.starts_with('\''))
      unreadable();
    const std::string_view quote = rest_.substr(0, 1);
    rest_.remove_prefix(1);
    const std::string_view value = until(quote);
    if (!known)
      return;
    element.text += value.size();
    if (attribute == "id") {
      if (!element.id.empty())
        unreadable();
      element.id = decoded(value);
    } else if (attribute == "style") {
      withoutComments(decoded(value));
    } else if (attribute == "href" || attribute == "xlink:href") {
      reference(element, decoded(value));
    }
  }

  // Only to something in the drawing, or a picture that is part of it.
  static void reference(Element& element, const std::string& value)
  {
    if (element.name != "image") {
      // A link to a page does nothing in a drawing.
      if (element.name == "a")
        return;
      if (!value.starts_with('#') || value.find_first_of("/\\") != std::string::npos)
        throw Unsupported("The drawing uses other files.");
      element.target = value.substr(1);
      return;
    }
    if (!value.starts_with("data:"))
      throw Unsupported("The drawing uses other files.");
    const std::string bytes = decodeBase64(std::string_view(value).substr(std::min(value.find(','), value.size())));
    const FileKind kind = fileKind(bytes);
    if (kind != FileKind::Png && kind != FileKind::Jpeg && kind != FileKind::Gif)
      throw Unsupported("A picture in the drawing is not PNG, JPEG or GIF.");
    const uint64_t pixels = pixelCount(bytes);
    if (pixels == 0 || pixels > kMaxPixels)
      throw Unsupported("A picture in the drawing is too large.");
    element.pixels = std::max(element.pixels, pixels);
  }

  std::string_view rest_;
  std::vector<Element> elements_;
  std::string style_;
  size_t count_ = 0;
  int current_ = -1;
  int skipped_ = 0; // open elements the library does not know
};

// Makes the copies of <use> elements as the library does it, only without drawing
// anything: an element that has its copies already is copied with them, so a short
// chain can become very large.
class Copies {
public:
  explicit Copies(std::vector<Element> elements) : all_(std::move(elements))
  {
    for (size_t i = 0; i < all_.size(); ++i) {
      if (!all_[i].id.empty())
        ids_.emplace(all_[i].id, static_cast<int>(i));
      count(all_[i]);
    }
    build(0);
  }

  uint64_t pixels() const { return pixels_; }

private:
  Element& at(int index) { return all_[static_cast<size_t>(index)]; }

  void count(const Element& element)
  {
    text_ += element.text;
    pixels_ += element.pixels;
    if (all_.size() > kMaxCopies || text_ > kMaxCopiedText || element.depth > kMaxNestedCopies)
      throw Unsupported("The drawing repeats its parts too often.");
    if (pixels_ > kMaxPixels)
      throw Unsupported("The pictures in the drawing are too large.");
  }

  int copy(int from, int parent, bool deep)
  {
    Element element = at(from);
    const std::vector<int> children = std::move(element.children);
    element.children.clear();
    element.parent = parent;
    element.depth = at(parent).depth + 1;
    const int index = static_cast<int>(all_.size());
    all_.push_back(std::move(element));
    at(parent).children.push_back(index);
    count(at(index));
    if (deep)
      for (const int child : children)
        copy(child, index, true);
    return index;
  }

  void build(int index)
  {
    if (at(index).name == "use")
      if (const auto found = ids_.find(at(index).target); found != ids_.end() && found->second != index && copies(index, found->second))
        copy(found->second, index, at(found->second).name != "use");
    const std::vector<int> children = at(index).children;
    for (const int child : children)
      build(child);
  }

  bool copies(int use, int target)
  {
    if (std::find(std::begin(kCopied), std::end(kCopied), at(target).name) == std::end(kCopied))
      return false;
    for (int above = at(use).parent; above >= 0; above = at(above).parent)
      if (at(above).id == at(target).id)
        return false;
    return true;
  }

  std::vector<Element> all_;
  std::map<std::string, int> ids_;
  size_t text_ = 0;
  uint64_t pixels_ = 0;
};

} // namespace

uint64_t scanSvg(std::string_view svg) { return Copies(Scan(svg).run()).pixels(); }

} // namespace shard::ui::themes
