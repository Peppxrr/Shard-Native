#include "themes/css/declaration.h"

#include "themes/css/color.h"

#include <RmlUi/Core/StyleSheetSpecification.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <optional>

namespace shard::ui::themes::css {

namespace {

using Words = std::vector<std::string>;

constexpr std::array<const char*, 4> kSides = {"top", "right", "bottom", "left"};

bool oneOf(std::string_view text, std::initializer_list<std::string_view> list) { return std::find(list.begin(), list.end(), text) != list.end(); }

std::string joinWords(const Words& words, const char* separator = " ", size_t from = 0)
{
  std::string out;
  for (size_t i = from; i < words.size(); ++i)
    out += (i > from ? separator : "") + words[i];
  return out;
}

// "center/cover" as "center / cover".
Words layerWords(const std::string& text)
{
  Words out;
  for (const std::string& word : split(text, ' ')) {
    const auto parts = split(word, '/');
    for (size_t i = 0; i < parts.size(); ++i) {
      if (i > 0)
        out.emplace_back("/");
      if (!parts[i].empty())
        out.push_back(parts[i]);
    }
  }
  return out;
}

constexpr const char* kTimelinePart = "The timeline draws this part and only takes its colours, borders, corners and opacity.";

struct Layer {
  std::string image; // "" for none
  std::optional<std::string> address; // what is in its url(); nothing for a gradient
  Words size, position;
  std::string repeat;
};

class Translator {
public:
  Translator(const Surroundings& around, std::vector<Problem>& problems) : around_(around), scope_(around.scope), problems_(problems) { scope_.approximations = &approximations_; }

  void add(const Declaration& declaration)
  {
    scope_.spend(64 + declaration.name.size() + declaration.value.size());
    current_ = &declaration;
    approximations_.clear();
    try {
      translate(declaration.name, declaration.value);
    } catch (const Unsupported& problem) {
      // All of it or nothing, like a browser.
      fresh_.clear();
      note(Problem::Kind::Dropped, problem.what());
      return;
    }
    keep();
    for (const std::string& reason : approximations_)
      note(Problem::Kind::Approximated, reason);
  }

  std::vector<Property> finish()
  {
    if (backgroundFrom_) {
      current_ = backgroundFrom_;
      approximations_.clear();
      try {
        emit("decorator", decorator());
        keep();
        for (const std::string& reason : approximations_)
          note(Problem::Kind::Approximated, reason);
      } catch (const Unsupported& problem) {
        note(Problem::Kind::Dropped, problem.what());
      }
    } else if (backgroundDetail_) {
      current_ = backgroundDetail_;
      note(Problem::Kind::Dropped, "This only works in the same rule as the picture.");
    }
    std::erase_if(out_, [](const Property& p) { return p.name.empty(); });
    return std::move(out_);
  }

private:
  void note(Problem::Kind kind, std::string reason) { problems_.push_back({kind, current_, std::move(reason)}); }

  // What the current declaration gave. Later ones win, so earlier ones can go.
  void keep()
  {
    for (Property& property : fresh_) {
      const auto [place, isNew] = places_.try_emplace(property.name, out_.size());
      if (!isNew) {
        Property& old = out_[place->second];
        if (old.important && !property.important)
          continue;
        old.name.clear();
        place->second = out_.size();
      }
      out_.push_back(std::move(property));
    }
    fresh_.clear();
  }

  void emit(const std::string& name, std::string rcss)
  {
    if (rcss.empty())
      throw Unsupported("The value cannot be read.");
    // Borders and the like are taken apart before. RmlUi resolves what is left,
    // such as "gap: var(--a)", in any order, whichever rule is more specific.
    if (rcss.find("var(") != std::string::npos && Rml::StyleSheetSpecification::GetShorthandId(name) != Rml::ShorthandId::Invalid)
      rcss = substitute(rcss, scope_);
    if (around_.accepts && !name.starts_with("--")) {
      std::string plain;
      try {
        plain = substitute(rcss, scope_);
      } catch (const Unsupported&) {
        // Only known while drawing.
      }
      scope_.spend(200 + 4 * plain.size());
      if (!plain.empty() && !around_.accepts(name, plain))
        throw Unsupported("\"" + name + ": " + plain + "\" is not available here.");
    }
    fresh_.push_back({name, std::move(rcss), current_->important});
  }

  std::string plain(const std::string& word) const
  {
    try {
      return lower(resolve(word, scope_));
    } catch (const Unsupported&) {
      return {};
    }
  }

  void edges(const std::string& prefix, const std::string& suffix, const Words& words)
  {
    if (words.empty() || words.size() > 4)
      throw Unsupported("One to four values are needed.");
    for (size_t side = 0; side < 4; ++side) {
      const size_t use = words.size() == 1 ? 0 : words.size() == 4 ? side : words.size() == 3 ? (side == 3 ? 1 : side) : side % 2;
      emit(prefix + kSides[side] + suffix, suffix == "-width" ? borderWidth(words[use]) : convert(words[use], scope_));
    }
  }

  // --- backgrounds -----------------------------------------------------------

  static Layer layerOf(const std::string& image)
  {
    const auto call = asCall(image);
    if (!call || (call->name != "url" && !isGradient(call->name)))
      throw Unsupported("\"" + image + "\" is not a picture.");
    return {image, call->name == "url" ? std::optional(unquote(call->arguments)) : std::nullopt, {}, {}, {}};
  }

  void background(const std::string& css)
  {
    std::vector<Layer> layers;
    std::string color = "transparent";
    for (const std::string& text : split(expand(css, scope_), ',')) {
      Layer layer;
      bool size = false;
      for (const std::string& word : layerWords(text)) {
        const std::string known = lower(word);
        const auto call = asCall(word);
        if (word == "/")
          size = true;
        else if (known == "none" || oneOf(known, {"scroll", "local", "fixed", "border-box", "padding-box", "content-box"}))
          continue;
        else if (call && (call->name == "url" || isGradient(call->name))) {
          const Layer found = layerOf(word);
          layer.image = found.image;
          layer.address = found.address;
        } else if (oneOf(known, {"repeat", "repeat-x", "repeat-y", "no-repeat", "space", "round"}))
          layer.repeat = known;
        else if (oneOf(known, {"left", "right", "top", "bottom", "center"}) || isLength(plain(word)))
          (size ? layer.size : layer.position).push_back(word);
        else if (oneOf(known, {"auto", "cover", "contain"}))
          layer.size.push_back(known);
        else
          color = word;
      }
      if (!layer.image.empty())
        layers.push_back(std::move(layer));
    }
    emit("background-color", convert(color, scope_));
    layers_ = std::move(layers);
    backgroundFrom_ = current_;
  }

  // Each layer uses the value at its place, starting over at the end.
  template <class F> void backgroundDetail(const std::string& css, F&& apply)
  {
    const Words values = split(expand(css, scope_), ',');
    scope_.spend(layers_.size() * 32);
    for (size_t i = 0; i < layers_.size(); ++i)
      apply(layers_[i], values[i % values.size()]);
    if (layers_.empty())
      backgroundDetail_ = current_;
  }

  std::string decorator()
  {
    std::string out;
    for (const Layer& layer : layers_) {
      if (around_.part == Part::Timeline)
        throw Unsupported(kTimelinePart);
      const bool whole = layer.size.empty() || layer.size[0] == "auto" || layer.size[0] == "cover" || layer.size[0] == "contain" || layer.size == Words{"100%", "100%"} ||
                         layer.size == Words{"100%"};
      if (!layer.address) {
        if (!whole)
          scope_.approximate("The gradient fills the whole element.");
        out += (out.empty() ? "" : ", ") + convertGradient(layer.image, scope_);
        continue;
      }
      PictureSize drawn;
      std::string fit = oneOf(layer.repeat, {"", "repeat", "space", "round"}) ? "repeat" : layer.repeat == "no-repeat" ? "scale-none" : layer.repeat;
      if (!layer.size.empty()) {
        const std::string &x = layer.size[0], &y = layer.size.size() > 1 ? layer.size[1] : "auto";
        if (x == "cover" || x == "contain") {
          fit = x;
        } else if (x == "100%" && y == "100%") {
          fit = "fill";
        } else if (x.ends_with('%') || y.ends_with('%')) {
          if (x != "100%" && y != "100%")
            scope_.approximate("The picture is shown as large as fits.");
          fit = "contain";
        } else if (x != "auto" || y != "auto") {
          drawn.width = x == "auto" ? 0 : size(x);
          drawn.height = y == "auto" ? 0 : size(y);
        }
      }
      drawn.stretched = oneOf(fit, {"cover", "contain", "fill"});
      const std::string path = around_.picture ? around_.picture(*layer.address, drawn) : throw Unsupported("Pictures are not available.");
      const auto [x, y] = convertPosition(layer.position.empty() ? Words{"0%", "0%"} : layer.position, scope_);
      out += (out.empty() ? "" : ", ") + std::string("image(") + quote(path) + " none " + fit + " " + x + " " + y + ")";
    }
    return out.empty() ? "none" : out;
  }

  double size(const std::string& word) const
  {
    const std::string value = convert(resolve(word, scope_), scope_);
    if (!value.ends_with("dp"))
      throw Unsupported("The size of the picture cannot be worked out.");
    return std::strtod(value.c_str(), nullptr);
  }

  // --- borders ---------------------------------------------------------------

  static bool isStyle(std::string_view word)
  {
    return oneOf(word, {"none", "hidden", "solid", "dashed", "dotted", "double", "groove", "ridge", "inset", "outset"});
  }

  std::string borderWidth(const std::string& word) const
  {
    const std::string known = lower(word);
    if (known == "1px" || known == "thin") // a hairline, at any scale
      return "1px";
    return known == "medium" ? "3dp" : known == "thick" ? "5dp" : convert(word, scope_);
  }

  void borderStyle(const std::string& style, const std::string& side)
  {
    if (style == "none" || style == "hidden")
      emit("border-" + side + "-width", "0");
    else if (style != "solid")
      scope_.approximate("Borders are always solid.");
  }

  void border(const std::string& css, const std::vector<std::string>& sides)
  {
    std::string width, color, style = "none";
    for (const std::string& word : split(expand(css, scope_), ' ')) {
      const std::string known = plain(word);
      if (isStyle(known))
        style = known;
      else if (isLength(known) || oneOf(known, {"thin", "medium", "thick"}))
        width = word;
      else
        color = word;
    }
    for (const std::string& side : sides) {
      const bool none = style == "none" || style == "hidden";
      emit("border-" + side + "-width", none ? "0" : width.empty() ? "3dp" : borderWidth(width));
      if (!none && !color.empty())
        emit("border-" + side + "-color", convert(color, scope_));
      if (!none)
        borderStyle(style, side);
    }
  }

  std::string radius(const std::string& word) const
  {
    const std::string known = plain(word);
    if (!known.ends_with('%'))
      return convert(word, scope_);
    if (std::strtod(known.c_str(), nullptr) >= 50)
      return "999dp";
    throw Unsupported("A radius cannot be a percentage.");
  }

  // --- text ------------------------------------------------------------------

  std::string family(const std::string& css) const
  {
    if (const auto call = asCall(css); call && call->name == "var" && oneOf(call->arguments, {"--font-ui", "--font-mono", "--font", "--mono"}) && scope_.find(call->arguments))
      return css;
    Words names;
    for (const std::string& name : split(resolve(css, scope_), ','))
      names.push_back(unquote(name));
    if (names.empty() || oneOf(lower(names[0]), {"inherit", "initial", "unset"}) || !around_.font)
      throw Unsupported("The font cannot be used.");
    return around_.font(names);
  }

  void font(const std::string& css)
  {
    const Words words = split(css, ' ');
    std::string style = "normal", weight = "normal";
    size_t i = 0;
    for (; i < words.size(); ++i) {
      const std::string known = plain(split(words[i], '/')[0]);
      if (known == "italic" || known == "oblique")
        style = "italic";
      else if (known == "bold" || (!known.empty() && known.find_first_not_of("0123456789") == std::string::npos && known != "0"))
        weight = words[i];
      else if (isLength(known))
        break;
      else if (!oneOf(known, {"normal", "small-caps"}))
        throw Unsupported("The font cannot be read.");
    }
    if (i + 1 >= words.size())
      throw Unsupported("The font needs a size and a family.");
    const Words size = split(words[i], '/');
    emit("font-style", style);
    emit("font-weight", convert(weight, scope_));
    emit("font-size", convert(size[0], scope_));
    if (size.size() > 1)
      emit("line-height", convert(size[1], scope_));
    emit("font-family", family(joinWords(words, " ", i + 1)));
  }

  void textShadow(const std::string& css)
  {
    const std::string value = expand(css, scope_);
    if (lower(value) == "none")
      return emit("font-effect", "none");
    std::string out;
    for (const std::string& part : split(value, ',')) {
      Words lengths;
      std::string color = "#000000";
      for (const std::string& word : split(part, ' '))
        if (isLength(plain(word)))
          lengths.push_back(convert(word, scope_));
        else
          color = convert(word, scope_);
      if (lengths.size() < 2)
        throw Unsupported("The shadow cannot be read.");
      const bool blurred = lengths.size() > 2 && std::strtod(lengths[2].c_str(), nullptr) > 0;
      out += out.empty() ? "" : ", ";
      out += blurred ? "glow(0dp " + lengths[2] + " " + lengths[0] + " " + lengths[1] + " " + color + ")" : "shadow(" + lengths[0] + " " + lengths[1] + " " + color + ")";
    }
    emit("font-effect", out);
  }

  // --- movement --------------------------------------------------------------

  void transition(const std::string& css)
  {
    std::string out;
    for (const std::string& part : split(expand(css, scope_), ',')) {
      std::string property = "all", times, curve = "cubic-out";
      int count = 0;
      for (const std::string& word : split(part, ' ')) {
        const std::string known = plain(word);
        if (isTime(known))
          times += (count++ ? " " : "") + convert(word, scope_);
        else if (const std::string timing = convertTiming(known); !timing.empty())
          curve = timing;
        else if (known != "allow-discrete")
          property = known;
      }
      if (property == "none")
        return emit("transition", "none");
      if (property == "background")
        property = "background-color";
      if (count == 0)
        continue;
      const std::string item = property + " " + times + " " + curve;
      // A shadow is a picture that would be drawn anew for every step.
      if (property == "box-shadow" || (around_.accepts && !around_.accepts("transition", item))) {
        scope_.approximate("\"" + property + "\" changes without a transition.");
        continue;
      }
      out += (out.empty() ? "" : ", ") + item;
    }
    emit("transition", out.empty() ? "none" : out);
  }

  void animation(const std::string& css)
  {
    std::string out;
    for (const std::string& part : split(expand(css, scope_), ',')) {
      std::string name, times, curve = "cubic-out", rest;
      for (const std::string& word : split(part, ' ')) {
        const std::string known = plain(word);
        if (isTime(known))
          times += " " + convert(word, scope_);
        else if (const std::string timing = convertTiming(known); !timing.empty())
          curve = timing;
        else if (known == "infinite" || known == "alternate" || known == "paused" || isLength(known + "px"))
          rest += " " + known;
        else if (known == "none")
          return emit("animation", "none");
        else if (known == "reverse" || known == "alternate-reverse")
          throw Unsupported("Animations cannot run backwards.");
        else if (!oneOf(known, {"normal", "running", "forwards", "backwards", "both"}))
          name = word;
      }
      if (name.empty() || times.empty())
        throw Unsupported("The animation needs a name and a duration.");
      out += (out.empty() ? "" : ", ") + trim(times + " " + curve + rest + " " + unquote(name));
    }
    emit("animation", out);
  }

  // --- variables -------------------------------------------------------------

  void variable(const std::string& name, const std::string& css)
  {
    if (name.starts_with("--icon-"))
      throw Unsupported("Icons can only be replaced for the whole app, in :root.");
    if (name == "--window-controls-w")
      throw Unsupported("The width of the window buttons can only be read.");
    if (oneOf(name, {"--font-ui", "--font-mono", "--font", "--mono"}))
      return emit(name, family(css));
    if (name == "--focus")
      return emit(name, focusColor(css));
    const std::string value = expand(css, scope_);
    // Pictures go where the variable is used.
    if (lower(value).find("url(") != std::string::npos)
      return;
    Words timing;
    for (const std::string& word : split(value, ' ')) {
      const std::string known = plain(word);
      timing.push_back(isTime(known) ? convert(word, scope_) : convertTiming(known));
    }
    if (!timing.empty() && std::none_of(timing.begin(), timing.end(), [](const std::string& word) { return word.empty(); }))
      return emit(name, joinWords(timing));
    emit(name, convert(css, scope_));
  }

  // It was a shadow, "0 0 0 3px var(--accent-soft)". Here the app draws the ring
  // and needs a colour that can be seen.
  std::string focusColor(const std::string& css) const
  {
    for (const std::string& part : split(expand(css, scope_), ','))
      for (const std::string& word : split(part, ' '))
        if (auto color = parseColor(plain(word))) {
          if (color->a >= 0.5)
            return convert(word, scope_);
          color->a = 1;
          scope_.approximate("The focus ring is drawn in the full colour.");
          return toHex(*color);
        }
    throw Unsupported("It has no colour.");
  }

  // ---------------------------------------------------------------------------

  static bool isLayout(const std::string& name)
  {
    static constexpr std::string_view kPrefixes[] = {"margin", "padding", "inset", "flex", "grid", "align-", "justify-", "place-", "overflow"};
    if (oneOf(name, {"position", "top", "right", "bottom", "left", "width", "height", "min-width", "min-height", "max-width", "max-height", "display", "gap", "row-gap",
                     "column-gap", "z-index", "float", "clear", "transform", "translate", "scale", "rotate", "order"}))
      return true;
    return std::any_of(std::begin(kPrefixes), std::end(kPrefixes), [&](std::string_view prefix) { return name.starts_with(prefix); });
  }

  static std::string cursor(const std::string& name)
  {
    static const std::map<std::string, std::string> table = {
        {"pointer", "pointer"}, {"text", "text"}, {"move", "move"}, {"all-scroll", "move"}, {"grab", "grab"}, {"grabbing", "grab"}, {"not-allowed", "unavailable"},
        {"no-drop", "unavailable"}, {"wait", "wait"}, {"progress", "wait"}, {"crosshair", "cross"}, {"ew-resize", "ew-resize"}, {"col-resize", "ew-resize"},
        {"ns-resize", "ns-resize"}, {"row-resize", "ns-resize"}, {"nwse-resize", "resize"}};
    const auto found = table.find(name);
    return found == table.end() ? "arrow" : found->second;
  }

  void translate(std::string name, const std::string& css)
  {
    if (name.starts_with("--"))
      return variable(name, css);
    if (oneOf(name, {"-webkit-app-region", "app-region", "color-scheme", "user-select", "-webkit-user-select", "will-change", "contain", "isolation", "appearance",
                     "-webkit-appearance", "-webkit-font-smoothing", "-moz-osx-font-smoothing", "text-rendering", "backface-visibility", "touch-action", "content",
                     "-webkit-tap-highlight-color", "scrollbar-gutter", "outline-offset", "content-visibility", "container-type", "container-name", "container"}))
      return note(Problem::Kind::Ignored, "This is about browsers.");
    if (around_.part == Part::Window && isLayout(name))
      throw Unsupported("The app decides where this part of the window is and how large.");
    if (around_.part == Part::Timeline && !name.starts_with("background") && !name.starts_with("border") && name != "color" && name != "opacity")
      throw Unsupported(kTimelinePart);
    if (const std::string known = lower(css); oneOf(known, {"inherit", "initial", "unset", "revert", "revert-layer"}))
      throw Unsupported("\"" + known + "\" is not available.");
    if (name.starts_with("-webkit-"))
      name.erase(0, 8);

    const Words words = split(css, ' ');
    const auto expanded = [&] { return split(expand(css, scope_), ' '); };

    if (name == "background")
      return background(css);
    if (name == "background-image") {
      const Words images = split(expand(css, scope_), ',');
      std::vector<Layer> layers;
      for (const std::string& image : images)
        if (lower(image) != "none")
          layers.push_back(layerOf(image));
      layers_ = std::move(layers);
      backgroundFrom_ = current_;
      return;
    }
    if (name == "background-size")
      return backgroundDetail(css, [](Layer& layer, const std::string& value) { layer.size = split(value, ' '); });
    if (name == "background-position")
      return backgroundDetail(css, [](Layer& layer, const std::string& value) { layer.position = split(value, ' '); });
    if (name == "background-repeat")
      return backgroundDetail(css, [](Layer& layer, const std::string& value) { layer.repeat = lower(value); });
    if (name == "background-attachment" || name == "background-origin" || (name == "background-clip" && lower(css) != "text"))
      return;

    if (name == "border" || name == "border-block" || name == "border-inline")
      return border(css, name == "border" ? Words{"top", "right", "bottom", "left"} : name == "border-block" ? Words{"top", "bottom"} : Words{"left", "right"});
    if (name == "border-width" || name == "border-color")
      return edges("border-", name.substr(6), expanded());
    if (name == "border-style") {
      const Words styles = expanded();
      for (size_t side = 0; side < 4; ++side)
        borderStyle(lower(styles[styles.size() == 1 ? 0 : styles.size() == 4 ? side : styles.size() == 3 ? (side == 3 ? 1 : side) : side % 2]), kSides[side]);
      return;
    }
    for (const char* side : kSides) {
      const std::string prefix = std::string("border-") + side;
      if (name == prefix)
        return border(css, {side});
      if (name == prefix + "-style")
        return borderStyle(lower(resolve(css, scope_)), side);
      if (name == prefix + "-width")
        return emit(name, borderWidth(css));
    }
    if (name == "border-radius") {
      const Words halves = split(expand(css, scope_), '/');
      if (halves.size() > 1)
        scope_.approximate("Corners are always round.");
      const Words corners = split(halves[0], ' ');
      if (corners.empty() || corners.size() > 4)
        throw Unsupported("One to four values are needed.");
      static constexpr std::array<const char*, 4> kCorners = {"top-left", "top-right", "bottom-right", "bottom-left"};
      for (size_t corner = 0; corner < 4; ++corner) {
        const size_t use = corners.size() == 1 ? 0 : corners.size() == 4 ? corner : corners.size() == 3 ? (corner == 3 ? 1 : corner) : corner % 2;
        emit(std::string("border-") + kCorners[corner] + "-radius", radius(corners[use]));
      }
      return;
    }
    if (name.starts_with("border-") && name.ends_with("-radius"))
      return emit(name, radius(split(css, ' ')[0]));
    if (name == "outline") {
      std::string width = "3px", color;
      for (const std::string& word : expanded()) {
        const std::string known = plain(word);
        if (known == "none" || known == "0" || known == "0px")
          return; // the app draws its ring in another way
        if (isLength(known))
          width = word;
        else if (!isStyle(known))
          color = word;
      }
      if (color.empty())
        throw Unsupported("The outline needs a colour.");
      scope_.approximate("The outline touches the element.");
      return emit("box-shadow", convert(color, scope_) + " 0dp 0dp 0dp " + convert(width, scope_));
    }

    if (name == "margin" || name == "padding")
      return edges(name + "-", "", expanded());
    if (name == "inset")
      return edges("", "", expanded());
    // Sides by reading direction. The app is always left to right.
    for (const std::string prefix : {"margin-", "padding-", "inset-"})
      for (const bool horizontal : {true, false}) {
        const std::string axis = prefix + (horizontal ? "inline" : "block");
        if (!name.starts_with(axis))
          continue;
        const std::string target = prefix == "inset-" ? "" : prefix, rest = name.substr(axis.size());
        const Words values = expanded();
        if (rest != "-end")
          emit(target + (horizontal ? "left" : "top"), convert(values[0], scope_));
        if (rest != "-start")
          emit(target + (horizontal ? "right" : "bottom"), convert(values.back(), scope_));
        return;
      }
    if (name == "inline-size" || name == "block-size")
      name = name == "inline-size" ? "width" : "height";

    if (name == "font")
      return font(css);
    if (name == "font-family")
      return emit(name, family(css));
    if (name == "text-shadow")
      return textShadow(css);
    if (name == "text-decoration" || name == "text-decoration-line")
      return emit("text-decoration", lower(words[0]));
    if (name == "cursor")
      return emit(name, cursor(lower(split(css, ',').back())));
    if (name == "opacity" && plain(css).ends_with('%'))
      return emit(name, std::to_string(std::strtod(plain(css).c_str(), nullptr) / 100));
    if (name == "transition")
      return transition(css);
    if (name == "animation")
      return animation(css);
    if (name == "overflow" || name == "overflow-x" || name == "overflow-y" || name == "flex" || name == "flex-flow" || name == "gap") {
      std::string value = lower(convert(expand(css, scope_), scope_));
      for (size_t at; (at = value.find("clip")) != std::string::npos;)
        value.replace(at, 4, "hidden");
      return emit(name, value);
    }
    if (name == "box-shadow" || name == "transform" || name == "filter" || name == "backdrop-filter")
      return emit(name, convert(expand(css, scope_), scope_));
    if (name == "mask-image" && lower(css) != "none") {
      const std::string image = expand(css, scope_);
      return emit(name, convertGradient(image, scope_));
    }
    emit(name, convert(css, scope_));
  }

  const Surroundings& around_;
  Scope scope_;
  std::vector<std::string> approximations_;
  std::vector<Problem>& problems_;
  std::vector<Property> fresh_, out_;     // of the current declaration, and of all before
  std::map<std::string, size_t> places_; // name -> where it is in out_
  const Declaration* current_ = nullptr;
  std::vector<Layer> layers_;
  const Declaration* backgroundFrom_ = nullptr;   // sets the pictures
  const Declaration* backgroundDetail_ = nullptr; // sizes or places them, but there are none
};

} // namespace

std::vector<Property> translateDeclarations(const std::vector<Declaration>& declarations, const Surroundings& around, std::vector<Problem>& problems)
{
  Translator translator(around, problems);
  for (const Declaration& declaration : declarations)
    translator.add(declaration);
  return translator.finish();
}

} // namespace shard::ui::themes::css
