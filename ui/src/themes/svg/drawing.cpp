#include "themes/svg/drawing.h"

#include "themes/css/syntax.h"
#include "themes/css/value.h"
#include "themes/svg/svg_scan.h"

#include <plutovg/plutovg.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <numeric>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace shard::ui::themes {

namespace {

using css::Unsupported;

// Nanoseconds, measured with the library.
constexpr double kPlain = 0.5;    // a pixel of one colour
constexpr double kShaded = 4;     // a pixel of a gradient or pattern
constexpr double kLayer = 6;      // a pixel of a layer: opacity
constexpr double kCut = 12;       // a pixel of a mask or clip path
constexpr double kStep = 6;       // a pixel along an outline, for each band
constexpr double kDash = 1600;
constexpr double kElement = 4000;
// The library works in bands of this many rows, or fewer when more pixels than
// this are touched by outlines. It follows the whole outline for every band.
constexpr double kBandRows = 42;
constexpr double kBandPixels = 170;
// Of a layer, which is not cut to the size of the picture.
constexpr double kMaxLayer = 64 * 1000 * 1000;
// Masks, patterns and markers that use others. The library goes as deep as they do.
constexpr int kMaxLevels = 12;
constexpr int kMaxSteps = 200 * 1000; // of working all this out

const std::string kNone;

// What an element hands down to those in it.
struct Style {
  const std::string* fill = &kNone;
  const std::string* stroke = &kNone;
  const std::string* width = &kNone;
  const std::string* dashes = &kNone;
  const std::string* markers[3] = {&kNone, &kNone, &kNone};
};

enum class Kind { Group, Shape, Box, Resource, Gradient, Hidden };

struct Item {
  lunasvg::Element element;
  Kind kind = Kind::Hidden;
  std::string_view name;
  Style style;
  std::vector<size_t> children;
  // Of the outline, in units of the drawing. Negative: not measured yet.
  double length = -1;
  double points = 4;
};

struct FreePath {
  void operator()(plutovg_path_t* path) const { plutovg_path_destroy(path); }
};

// Broken numbers count as very large ones. Boxes without anything in them are
// smaller than nothing.
double sane(double value) { return value < 0 ? 0 : value < 1e9 ? value : 1e9; }

double number(const std::string& text, double missing)
{
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  return end == text.c_str() ? missing : *end == '%' ? value / 100 : value;
}

// Where a line starts or ends, in units of the drawing. `whole` is for percentages.
double place(const std::string& text, double whole)
{
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (end == text.c_str())
    return 0;
  const std::string unit = css::trim(end);
  for (const auto& [name, size] : {std::pair{"", 1.0}, {"px", 1.0}, {"%", whole / 100}, {"in", 96.0}, {"cm", 37.8}, {"mm", 3.78}, {"pt", 1.34}, {"pc", 16.0}})
    if (unit == name)
      return value * size;
  return value * 1e9; // depends on a font, whose size can be anything
}

int numbers(const std::string& text, double* values, int most)
{
  int count = 0;
  for (const char* at = text.c_str(); *at && count < most;) {
    char* end = nullptr;
    const double value = std::strtod(at, &end);
    if (end != at)
      values[count++] = value;
    at = end == at ? at + 1 : end;
  }
  return count;
}

} // namespace

class Drawing::Parts {
public:
  explicit Parts(const lunasvg::Document& document) : document_(document)
  {
    constexpr std::pair<std::string_view, Kind> kinds[] = {
        {"g", Kind::Group},         {"svg", Kind::Group},         {"use", Kind::Group},     {"path", Kind::Shape},
        {"polygon", Kind::Shape},   {"polyline", Kind::Shape},    {"line", Kind::Box},      {"rect", Kind::Box},
        {"circle", Kind::Box},      {"ellipse", Kind::Box},       {"image", Kind::Box},     {"pattern", Kind::Resource},
        {"mask", Kind::Resource},   {"clipPath", Kind::Resource}, {"marker", Kind::Resource}, {"linearGradient", Kind::Gradient},
        {"radialGradient", Kind::Gradient}};
    // The library does not tell what an element is, only which ones are of a
    // kind, in the order of the drawing.
    for (const auto& [name, kind] : kinds)
      if (lunasvg::ElementList found = document.querySelectorAll(std::string(name)); !found.empty())
        waiting_.push_back({name, kind, std::move(found), 0});
    read(document.documentElement(), {});
    waiting_.clear();
    for (const Item& item : items_)
      for (const Item* part : uses(item))
        levels(*part, 1);
  }

  double time(double width, double height)
  {
    canvas_ = {width, height};
    scale_ = std::max(width / document_.width(), height / document_.height());
    inside_ = 1;
    steps_ = 0;
    used_.clear();
    return drawn(0) / 1e6;
  }

private:
  struct Waiting {
    std::string_view name;
    Kind kind;
    lunasvg::ElementList elements;
    size_t next;
  };

  struct Area {
    double width, height;
    double pixels() const { return width * height; }
  };

  size_t read(const lunasvg::Element& element, Style style)
  {
    const size_t index = items_.size();
    items_.emplace_back().element = element;
    for (Waiting& kind : waiting_)
      if (kind.next < kind.elements.size() && kind.elements[kind.next] == element) {
        ++kind.next;
        items_[index].kind = kind.kind;
        items_[index].name = kind.name;
      }
    const auto inherit = [&](const char* name, const std::string*& value) {
      if (const std::string& own = element.getAttribute(name); !own.empty() && own != "inherit")
        value = &own;
    };
    inherit("fill", style.fill);
    inherit("stroke", style.stroke);
    inherit("stroke-width", style.width);
    inherit("stroke-dasharray", style.dashes);
    inherit("marker-start", style.markers[0]);
    inherit("marker-mid", style.markers[1]);
    inherit("marker-end", style.markers[2]);
    items_[index].style = style;
    double view[4] = {};
    numbers(element.getAttribute("viewBox"), view, 4);
    for (const double size : {view[2], view[3], number(element.getAttribute("width"), 0), number(element.getAttribute("height"), 0)})
      largest_ = std::max(largest_, sane(size));
    if (const std::string& id = element.getAttribute("id"); !id.empty())
      ids_.emplace(id, index);
    for (const lunasvg::Node& child : element.children())
      if (child.isElement()) {
        const size_t at = read(child.toElement(), style);
        items_[index].children.push_back(at);
      }
    return index;
  }

  // The element a "url(#id)" names.
  const Item* target(const std::string& value) const
  {
    const size_t url = value.find("url");
    const size_t start = url == std::string::npos ? url : value.find_first_of("#'\"", url);
    if (start == std::string::npos)
      return nullptr;
    const size_t id = value.find('#', start);
    const size_t end = value.find(value[start] == '#' ? ')' : value[start], start + 1);
    return id == std::string::npos || id > end ? nullptr : named(value.substr(id + 1, end - id - 1));
  }

  const Item* named(const std::string& id) const
  {
    const lunasvg::Element element = document_.getElementById(id);
    const auto [first, last] = ids_.equal_range(id);
    for (auto it = first; it != last; ++it)
      if (items_[it->second].element == element)
        return &items_[it->second];
    return nullptr;
  }

  // The masks, patterns and so on an element is drawn with.
  std::vector<const Item*> uses(const Item& item) const
  {
    std::vector<const Item*> found;
    const auto add = [&](const Item* part) {
      if (part && part->kind == Kind::Resource)
        found.push_back(part);
    };
    for (const char* cut : {"mask", "clip-path"})
      add(target(item.element.getAttribute(cut)));
    if (item.kind == Kind::Shape || item.kind == Kind::Box)
      for (const std::string* paint : {item.style.fill, item.style.stroke, item.style.markers[0], item.style.markers[1], item.style.markers[2]})
        add(target(*paint));
    if (const std::string& href = item.element.getAttribute("href"); item.kind == Kind::Resource && href.starts_with('#'))
      add(named(href.substr(1)));
    return found;
  }

  // How many of them use each other. A part that uses itself has no end.
  int levels(const Item& item, int above)
  {
    if (above > kMaxLevels)
      throw Unsupported("The drawing uses masks or patterns in each other too often.");
    const auto index = static_cast<size_t>(&item - items_.data());
    const auto known = levels_.find(index);
    int below = 0;
    if (known != levels_.end()) {
      below = known->second;
    } else {
      for (const Item* part : uses(item))
        below = std::max(below, levels(*part, above + 1));
      for (const size_t child : item.children)
        below = std::max(below, levels(items_[child], above) - 1);
      levels_[index] = below;
    }
    if (above + below > kMaxLevels)
      throw Unsupported("The drawing uses masks or patterns in each other too often.");
    return below + 1;
  }

  // Width and height in units of the element. The library has none for a line
  // that runs left or up: there they are below zero, and its debug build ends
  // the app when it is asked.
  Area box(const Item& item) const
  {
    if (item.name != "line") {
      const lunasvg::Box box = item.element.getBoundingBox();
      return {box.w, box.h};
    }
    const auto along = [&](const char* from, const char* to) {
      return std::abs(place(item.element.getAttribute(to), largest_) - place(item.element.getAttribute(from), largest_)) + 2 * sane(number(*item.style.width, 1));
    };
    return {along("x1", "x2"), along("y1", "y2")};
  }

  // On the picture, before it is cut off at the edges.
  Area area(const Item& item) const
  {
    const Area size = box(item);
    const lunasvg::Matrix matrix = item.element.getGlobalMatrix();
    const double width = sane(size.width), height = sane(size.height);
    return {sane((std::abs(matrix.a) * width + std::abs(matrix.c) * height) * scale_ * inside_),
            sane((std::abs(matrix.b) * width + std::abs(matrix.d) * height) * scale_ * inside_)};
  }
  Area visible(const Item& item) const
  {
    const Area whole = area(item);
    return {std::min(whole.width, canvas_.width), std::min(whole.height, canvas_.height)};
  }
  // What is drawn on its own first, to be put on the picture as a whole. For the
  // lines above that is as large as the picture.
  double separate(const Item& item) const { return (item.name == "line" ? canvas_ : visible(item)).pixels() * kLayer; }

  static double enlargement(const Item& item)
  {
    const lunasvg::Matrix matrix = item.element.getGlobalMatrix();
    return std::max(std::hypot(matrix.a, matrix.b), std::hypot(matrix.c, matrix.d));
  }
  // Pixels for one unit of the element.
  double enlarged(const Item& item) const { return sane(enlargement(item) * scale_ * inside_); }

  double outline(double length, double rows) const
  {
    const double bands = std::clamp(std::max(length / kBandPixels, rows / kBandRows), 1.0, std::max(1.0, rows));
    return kStep * length * bands;
  }

  // Everything drawn for an element, with those in it.
  double drawn(size_t index)
  {
    Item& item = items_[index];
    if (++steps_ > kMaxSteps)
      throw Unsupported("The drawing takes too long to draw.");
    if (item.kind == Kind::Hidden || item.kind == Kind::Resource || item.kind == Kind::Gradient)
      return 0;
    double cost = kElement;
    if (const std::string& opacity = item.element.getAttribute("opacity"); !opacity.empty() && number(opacity, 1) < 1)
      cost += separate(item);
    for (const char* cut : {"mask", "clip-path"})
      if (const Item* resource = target(item.element.getAttribute(cut))) {
        const Area layer = area(item);
        cost += separate(item) + used(item, *resource) + (fits(layer) ? this->layer(layer) * kCut : 0);
      }
    if (item.kind == Kind::Group) {
      for (const size_t child : item.children)
        cost += drawn(child);
      return cost;
    }
    return cost + shape(item);
  }

  // The library leaves out what is larger.
  static bool fits(const Area& area) { return area.width < 32768 && area.height < 32768; }

  double layer(const Area& area) const
  {
    if (area.pixels() > kMaxLayer)
      throw Unsupported("The drawing is too large in parts.");
    return area.pixels();
  }

  double shape(Item& item)
  {
    const Area seen = visible(item);
    if (item.name == "image")
      return seen.pixels() * kShaded;

    // Both in pixels of the picture.
    const double large = enlarged(item);
    if (item.kind == Kind::Shape && item.length < 0) {
      const std::unique_ptr<plutovg_path_t, FreePath> path(plutovg_path_create());
      // A list of points reads like a path that has only lines.
      const std::string text = item.name == "path" ? item.element.getAttribute("d") : "M" + item.element.getAttribute("points");
      plutovg_path_parse(path.get(), text.c_str(), static_cast<int>(text.size()));
      item.length = sane(static_cast<double>(plutovg_path_length(path.get())));
      const plutovg_path_element_t* elements = nullptr;
      item.points = plutovg_path_get_elements(path.get(), &elements);
    }
    const double length = item.kind == Kind::Shape ? sane(item.length * large) : 2 * (area(item).width + area(item).height);
    // Only long lines are followed outside of the band. Curves are many short ones.
    const bool simple = item.kind == Kind::Box && item.name != "line";
    const auto edges = [&](double pixels) { return simple ? 4 * kStep * pixels : outline(pixels, seen.height); };

    double cost = painted(item, *item.style.fill, seen, true) + edges(length);
    if (!item.style.stroke->empty() && *item.style.stroke != "none") {
      const double width = sane(number(*item.style.width, 1) * large);
      double stroke = 2 * length + 4 * item.points * width;
      double dash[64] = {};
      const int count = numbers(*item.style.dashes, dash, 64);
      if (const double sum = std::accumulate(dash, dash + count, 0.0, [](double a, double b) { return a + std::abs(b); }); sum > 0) {
        const double dashes = length / (sum * large) * count;
        cost += dashes * kDash;
        stroke += dashes * 2 * width;
      }
      cost += painted(item, *item.style.stroke, seen, false) + edges(sane(stroke));
    }
    for (size_t i = 0; i < 3; ++i)
      if (const Item* marker = target(*item.style.markers[i]))
        cost += used(item, *marker) * (i == 1 ? item.points : 1);
    return cost;
  }

  double painted(const Item& item, const std::string& paint, const Area& seen, bool filled)
  {
    // Without a colour it is filled with black, and has no stroke.
    if (paint == "none" || (paint.empty() && !filled))
      return 0;
    const Item* server = target(paint);
    if (!server)
      return seen.pixels() * kPlain;
    double cost = seen.pixels() * kShaded;
    if (server->kind == Kind::Resource)
      cost += used(item, *server) + layer(tile(item, *server)) * kPlain;
    return cost;
  }

  // An attribute of a pattern. It can come from another pattern.
  const std::string& inherited(const Item& pattern, const char* name) const
  {
    const Item* at = &pattern;
    for (int steps = 0; at && steps < kMaxLevels; ++steps) {
      if (const std::string& own = at->element.getAttribute(name); !own.empty())
        return own;
      const std::string& next = at->element.getAttribute("href");
      at = next.starts_with('#') ? named(next.substr(1)) : nullptr;
    }
    return kNone;
  }

  // One tile of a pattern.
  Area tile(const Item& user, const Item& pattern) const
  {
    const bool absolute = inherited(pattern, "patternUnits") == "userSpaceOnUse";
    const Area box = this->box(user);
    plutovg_matrix_t matrix;
    const std::string& transform = inherited(pattern, "patternTransform");
    if (!plutovg_matrix_parse(&matrix, transform.c_str(), static_cast<int>(transform.size())))
      plutovg_matrix_init_identity(&matrix);
    const double large = enlarged(user);
    const Area tile{sane(number(inherited(pattern, "width"), 0) * (absolute ? 1 : box.width) * std::hypot(matrix.a, matrix.b) * large),
                    sane(number(inherited(pattern, "height"), 0) * (absolute ? 1 : box.height) * std::hypot(matrix.c, matrix.d) * large)};
    return fits(tile) ? tile : Area{0, 0};
  }

  // Pixels for one unit in a part, where an element uses it.
  double unit(const Item& user, const Item& part) const
  {
    double view[4] = {};
    const bool hasView = numbers(inherited(part, "viewBox"), view, 4) == 4 && view[2] > 0 && view[3] > 0;
    if (part.name == "marker") {
      const double size = std::max(number(part.element.getAttribute("markerWidth"), 3), number(part.element.getAttribute("markerHeight"), 3));
      const double width = part.element.getAttribute("markerUnits") == "userSpaceOnUse" ? 1 : number(*user.style.width, 1);
      return enlarged(user) * width * (hasView ? size / std::min(view[2], view[3]) : 1);
    }
    if (part.name == "pattern" && hasView) {
      const Area size = tile(user, part);
      return std::max(size.width / view[2], size.height / view[3]);
    }
    for (const char* units : {"patternContentUnits", "maskContentUnits", "clipPathUnits"})
      if (inherited(part, units) == "objectBoundingBox") {
        const Area box = this->box(user);
        return enlarged(user) * std::max(box.width, box.height);
      }
    return enlarged(user);
  }

  // Everything in a mask, clip path, marker or pattern, for one use of it.
  double used(const Item& user, const Item& part)
  {
    const double before = inside_;
    const Area around = canvas_;
    // They are drawn on a picture of their own, which can be larger.
    if (part.name == "pattern")
      canvas_ = tile(user, part);
    else if (part.name != "marker")
      canvas_ = fits(area(user)) ? area(user) : Area{1, 1};
    inside_ = sane(unit(user, part)) / std::max(1e-9, enlargement(part) * scale_);
    const std::tuple key(static_cast<size_t>(&part - items_.data()), inside_, canvas_.width, canvas_.height);
    const auto known = used_.find(key);
    double cost = known == used_.end() ? 0 : known->second;
    if (known == used_.end())
      for (const size_t child : part.children)
        cost += drawn(child);
    inside_ = before;
    canvas_ = around;
    if (known != used_.end())
      return cost;
    for (const Item* other : uses(part))
      cost += used(user, *other);
    return used_[key] = cost;
  }

  const lunasvg::Document& document_;
  std::vector<Waiting> waiting_;
  std::vector<Item> items_;
  std::multimap<std::string, size_t> ids_;
  std::map<size_t, int> levels_;
  double largest_ = 1; // width or height of anything

  Area canvas_{0, 0}; // what is drawn on
  double scale_ = 1;
  double inside_ = 1; // how much larger things are in the part that is measured
  std::map<std::tuple<size_t, double, double, double>, double> used_;
  int steps_ = 0;
};

Drawing::Drawing(const std::string& svg)
{
  std::string_view text = svg;
  if (text.starts_with("\xEF\xBB\xBF"))
    text.remove_prefix(3);
  pixels_ = scanSvg(text);
  document_ = lunasvg::Document::loadFromData(text.data(), text.size());
  if (!document_)
    throw Unsupported("The drawing cannot be read.");
  // Before anything else: asking for the size already follows the masks.
  parts_ = std::make_unique<Parts>(*document_);
  if (!(document_->width() > 0) || !(document_->height() > 0))
    throw Unsupported("The drawing has no size.");
}

Drawing::~Drawing() = default;

double Drawing::drawingTime(double width, double height) { return parts_->time(width, height); }

} // namespace shard::ui::themes
