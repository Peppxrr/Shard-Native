#include "themes/translator.h"

#include "services/text.h"
#include "themes/css/declaration.h"
#include "themes/css/selector.h"
#include "themes/css/syntax.h"

#include "shard/themes/theme_validation.h"

#include <RmlUi/Core/PropertyDictionary.h>
#include <RmlUi/Core/StyleSheetSpecification.h>

#include <algorithm>
#include <set>

namespace shard::ui::themes {

namespace {

using css::Declaration;
using css::Rule;
using css::Unsupported;
using Kind = ThemeNote::Kind;

constexpr int kMaxSheets = 64;
constexpr int kMaxDepth = 8;
constexpr size_t kMaxSelector = 4096; // characters, with those of the rules around it
constexpr size_t kMaxCondition = 1024;
constexpr size_t kMaxNotes = 500;
// Of the result. RmlUi reads it all before the next frame, and compares every
// selector with all others and with every element. These take about a second.
constexpr size_t kMaxSheet = 4 * 1024 * 1024;
constexpr size_t kMaxSelectorCost = 8'000;

// Two for each selector and one for every 16 characters. The style sheet of the
// whole old app comes to 3,000.
size_t selectorCost(std::string_view list) { return 2 * (1 + static_cast<size_t>(std::count(list.begin(), list.end(), ','))) + list.size() / 16; }

// Variables of Theme API 1 the app itself does not need. A theme may use them
// without setting them.
constexpr const char* kDefaults = R"(:root {
  --accent-grad: linear-gradient(var(--accent), var(--accent)); --accent-grad-soft: linear-gradient(var(--accent-soft), var(--accent-soft));
  --shadow-1: 0 1px 2px rgba(0, 0, 0, .32); --shadow-2: 0 12px 40px rgba(2, 4, 10, .55); --shadow-3: 0 30px 90px rgba(2, 4, 10, .66);
  --font: var(--font-ui); --mono: var(--font-mono);
  --t: 160ms cubic-bezier(.2, .6, .2, 1); --t-fast: 110ms cubic-bezier(.2, .6, .2, 1);
  --page-width: 1800px; --settings-content-width: 1080px;
  --player-controls-bg: var(--bg-1); --player-overlay-bg: linear-gradient(transparent, rgba(0, 0, 0, .76) 46%, rgba(0, 0, 0, .9)); --player-overlay-fg: var(--media-badge-fg);
})";

// These follow another variable in Theme API 1, but have values of their own in
// this app. A CSS theme that changes the other one expects them to follow.
struct Follower {
  const char *variable, *leader;
};
constexpr Follower kFollowers[] = {{"--focus", "--accent"}, {"--control-radius", "--r-md"}};

// What a variable did in Theme API 1 and does not do in this app by itself. It
// does again in a CSS theme that sets it.
struct FormerUse {
  const char *variable, *css;
};
constexpr FormerUse kFormerUses[] = {
    {"--accent-grad", ".btn--primary, .toggle[data-checked=\"true\"] .toggle__track, shard-meter[plain] div { background-image: var(--accent-grad); }"},
    {"--shadow-2", ".popover, .toast, .tooltip { box-shadow: var(--shadow-2); }"},
    {"--shadow-3", ".modal__panel { box-shadow: var(--shadow-3); }"},
    {"--player-controls-bg", "[data-shard-slot=\"player-controls\"] { background: var(--player-controls-bg); }"},
    {"--player-overlay-bg", "[data-fullscreen=\"true\"] [data-shard-slot=\"player-controls\"] { background: var(--player-overlay-bg); }"},
    // The app writes in white on this colour, Theme API 1 wrote in the colour
    // itself, so themes have light ones.
    {"--danger", ".btn--danger, .btn--danger:hover, .btn--danger:active { background-color: var(--danger-soft); color: var(--danger); }"},
};

// Cards in Theme API 1 that lie flat on the page in this app. They get their
// padding back when a theme gives them a background.
constexpr const char* kFormerCards[] = {"[data-shard-component=\"capture-hero\"]", "[data-shard-slot=\"capture-primary\"]"};

struct StyleRule {
  const ThemeSource* source = nullptr;
  std::string selector; // as written
  std::vector<css::Selector> selectors;
  std::vector<std::string> media; // conditions that must all hold, as written
  std::vector<Declaration> declarations;
  int line = 0;
};

// What ends up in the sheet, in this order.
struct Item {
  std::optional<StyleRule> rule; // translated later, when all variables are known
  // Finished, from a native sheet. `rule` is only there for its variables then.
  bool native = false;
  std::string text;
  size_t selectorCost = 0; // of `text`
  int keyframes = -1; // or one of keyframes_, which has to wait too
};

std::string shorten(std::string text, size_t most = 120)
{
  if (text.size() > most) {
    size_t end = most - 3;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
      --end;
    text = text.substr(0, end) + "...";
  }
  return text;
}

class Translator {
public:
  Translator(const TranslatorInput& input, ThemeAssets& assets) : input_(input), assets_(assets), work_(input.work ? *input.work : ownWork_) {}

  Translation run()
  {
    try {
      read();
      findVariables();
      if (!input_.variablesOnly)
        write();
    } catch (const css::TooMuchWork& problem) {
      out_.complete = false;
      if (out_.notes.size() > kMaxNotes)
        out_.notes.pop_back();
      out_.notes.push_back({Kind::Dropped, file_, line_, "", "", "", std::string(problem.what()) + " The rest of the theme was left out."});
    }
    return std::move(out_);
  }

private:
  void read()
  {
    const ThemeSource defaults{"", "", kDefaults, false};
    for (const Rule& rule : css::parse(input_.base))
      if (rule.prelude == "body")
        for (const Declaration& declaration : rule.declarations)
          if (declaration.name.starts_with("--"))
            base_[declaration.name] = declaration.value;
    addSheet(defaults, {}, 0);
    defaults_ = sources_.back().get();
    const size_t start = items_.size();
    for (const ThemeSource& source : input_.sources) {
      importing_ = {source.address};
      addSheet(source, {}, 0);
    }
    addMissing(start);
  }

  void write()
  {
    for (const Item& item : items_) {
      if (item.native)
        append(item.text, item.selectorCost);
      else if (item.rule)
        writeRule(*item.rule);
      else
        writeKeyframes(keyframes_[static_cast<size_t>(item.keyframes)]);
    }
  }

  void append(const std::string& rcss, size_t selectorCost)
  {
    selectorCost_ += selectorCost;
    if (out_.rcss.size() + rcss.size() > kMaxSheet || selectorCost_ > kMaxSelectorCost)
      throw css::TooMuchWork();
    out_.rcss += rcss;
  }

  // Where the work goes to, for the note if it gets too much.
  void at(const ThemeSource& source, int line)
  {
    if (source.file.empty())
      return;
    file_ = source.file;
    line_ = line;
  }

  css::Scope scope(const css::Variables* own) const
  {
    css::Scope scope;
    scope.root = &root_;
    scope.own = own;
    scope.elsewhere = &elsewhere_;
    scope.broken = &broken_;
    scope.work = &work_;
    return scope;
  }

  void variables(const std::string& name, const std::string& value)
  {
    std::vector<css::Problem> problems;
    for (const css::Property& property : css::translateDeclarations({{name, value, false, 0}}, surroundings(nullptr, css::Part::Normal), problems))
      try {
        out_.variables[name] = css::substitute(property.value, scope(nullptr));
      } catch (const Unsupported&) {
        // Depends on something that is only set in places.
      }
  }

  void note(Kind kind, const ThemeSource& source, int line, std::string selector, std::string property, std::string value, std::string reason)
  {
    if (source.file.empty())
      return; // the defaults above
    ThemeNote note{kind, source.file, line, shorten(std::move(selector)), shorten(std::move(property)), shorten(std::move(value)), shorten(std::move(reason), 300)};
    if (out_.notes.size() > kMaxNotes || !noted_.insert(note).second)
      return;
    if (out_.notes.size() == kMaxNotes)
      note = {Kind::Dropped, source.file, line, "", "", "", "There is more like this, which is not listed."};
    out_.notes.push_back(std::move(note));
  }

  // --- reading ---------------------------------------------------------------

  void addSheet(const ThemeSource& source, const std::vector<std::string>& media, int depth)
  {
    sources_.push_back(std::make_unique<ThemeSource>(source));
    ThemeSource& kept = *sources_.back();
    at(kept, 0);
    work_.spend(4 * kept.text.size());
    kept.text = services::sanitizeUtf8(kept.text); // what reads the result later may not expect anything else
    const std::string text = kept.address.empty() ? kept.text : shard::themes::rewriteThemeUrls(kept.text, kept.address);
    if (kept.native)
      addNative(kept, css::parse(text), depth);
    else
      addRules(kept, css::parse(text), "", media, depth);
  }

  void import(const ThemeSource& from, const Rule& rule, const std::vector<std::string>& media, int depth)
  {
    auto words = css::split(std::string_view(rule.prelude).substr(7), ' ');
    const std::string address = words.empty() ? "" : css::unquote(css::asCall(words[0]) ? css::asCall(words[0])->arguments : words[0]);
    try {
      if (address.empty())
        throw Unsupported("The address cannot be read.");
      if (std::find(importing_.begin(), importing_.end(), address) != importing_.end())
        throw Unsupported("The style sheet imports itself.");
      if (depth >= kMaxDepth || static_cast<int>(sources_.size()) >= kMaxSheets)
        throw Unsupported("Too many style sheets import each other.");
      std::vector<std::string> conditions = media;
      std::string condition;
      for (size_t i = 1; i < words.size(); ++i)
        if (!css::lower(words[i]).starts_with("layer"))
          condition += (condition.empty() ? "" : " ") + words[i];
      if (!condition.empty())
        conditions.push_back(condition);
      ThemeSource source;
      source.text = assets_.sheet(address);
      source.address = address;
      constexpr std::string_view kLocal = "shard-theme://local/";
      source.file = address.starts_with(kLocal) ? address.substr(kLocal.size()) : address;
      source.native = source.file.ends_with(".rcss");
      importing_.push_back(address);
      addSheet(source, conditions, depth + 1);
      importing_.pop_back();
    } catch (const Unsupported& problem) {
      note(Kind::Dropped, from, rule.line, "", "@import", address, problem.what());
    }
  }

  void addRules(const ThemeSource& source, const std::vector<Rule>& rules, const std::string& parent, const std::vector<std::string>& media, int depth)
  {
    for (const Rule& rule : rules) {
      at(source, rule.line);
      const std::string name = css::lower(std::string_view(rule.prelude).substr(0, rule.prelude.find_first_of(" \t\r\n(\"'")));
      const std::string rest = css::trim(std::string_view(rule.prelude).substr(name.size()));
      if (!rule.prelude.starts_with('@')) {
        addStyle(source, rule, parent, media, depth);
      } else if (name == "@import") {
        import(source, rule, media, depth);
      } else if (name == "@media") {
        if (rest.size() > kMaxCondition) {
          note(Kind::Dropped, source, rule.line, rule.prelude, "", "", "The condition is too long.");
          continue;
        }
        std::vector<std::string> inner = media;
        inner.push_back(rest);
        // "@media" inside of a rule holds declarations for that rule.
        addStyleParts(source, rule, parent, inner, depth);
      } else if (name == "@supports" || name == "@layer" || name == "@scope") {
        addStyleParts(source, rule, parent, media, depth);
      } else if (name == "@keyframes" || name == "@-webkit-keyframes") {
        addKeyframes(source, rule, rest);
      } else if (name == "@font-face") {
        addFontFace(source, rule);
      } else if (name != "@charset") {
        note(Kind::Dropped, source, rule.line, rule.prelude, "", "", name + " is not available.");
      }
    }
  }

  void addStyleParts(const ThemeSource& source, const Rule& rule, const std::string& parent, const std::vector<std::string>& media, int depth)
  {
    if (!parent.empty() && !rule.declarations.empty())
      addStyleRule(source, parent, rule, media);
    addRules(source, rule.rules, parent, media, depth);
  }

  void addStyle(const ThemeSource& source, const Rule& rule, const std::string& parent, const std::vector<std::string>& media, int depth)
  {
    std::string selector = rule.prelude;
    if (!parent.empty()) {
      selector.clear();
      const std::string outer = css::split(parent, ',').size() > 1 ? ":is(" + parent + ")" : parent;
      for (const std::string& part : css::split(rule.prelude, ',')) {
        selector += selector.empty() ? "" : ", ";
        if (part.find('&') == std::string::npos)
          selector += outer + " " + part;
        else
          for (const char c : part) {
            selector += c == '&' ? outer : std::string(1, c);
            if (selector.size() > kMaxSelector)
              break;
          }
        if (selector.size() > kMaxSelector)
          break;
      }
    }
    if (selector.size() > kMaxSelector) {
      note(Kind::Dropped, source, rule.line, selector, "", "", "The selector is too long.");
      return;
    }
    addStyleRule(source, selector, rule, media);
    addRules(source, rule.rules, selector, media, depth);
  }

  void addStyleRule(const ThemeSource& source, const std::string& selector, const Rule& rule, const std::vector<std::string>& media)
  {
    // Copies of both are kept.
    work_.spend(64 + selector.size());
    for (const std::string& condition : media)
      work_.spend(condition.size());
    for (const Declaration& declaration : rule.declarations)
      work_.spend(64 + declaration.value.size());
    if (rule.declarations.empty() || (input_.variablesOnly && !setsVariables(rule)))
      return;
    Item item;
    item.rule = StyleRule{&source, selector, css::mapSelectors(selector, &work_), media, rule.declarations, rule.line};
    for (const css::Selector& mapped : item.rule->selectors)
      if (!mapped.error.empty())
        note(Kind::Dropped, source, rule.line, selector, "", "", mapped.error);
    std::erase_if(item.rule->selectors, [](const css::Selector& mapped) { return !mapped.error.empty(); });
    if (!item.rule->selectors.empty())
      items_.push_back(std::move(item));
  }

  static bool setsVariables(const Rule& rule)
  {
    return std::any_of(rule.declarations.begin(), rule.declarations.end(), [](const Declaration& d) { return d.name.starts_with("--"); });
  }

  void addKeyframes(const ThemeSource& source, const Rule& rule, const std::string& name)
  {
    if (input_.variablesOnly)
      return;
    if (name.size() > 128) {
      note(Kind::Dropped, source, rule.line, rule.prelude, "", "", "The name is too long.");
      return;
    }
    // Variables may still change, so this is written with the rules.
    keyframes_.push_back({&source, css::unquote(name), rule});
    Item item;
    item.keyframes = static_cast<int>(keyframes_.size()) - 1;
    items_.push_back(std::move(item));
  }

  static std::string find(const Rule& rule, std::string_view name)
  {
    for (auto it = rule.declarations.rbegin(); it != rule.declarations.rend(); ++it)
      if (it->name == name)
        return it->value;
    return {};
  }

  void addFontFace(const ThemeSource& source, const Rule& rule)
  {
    const std::string family = css::unquote(find(rule, "font-family"));
    std::string reason = "It names no font file.";
    // The first that works: local(...) and other formats come before or after.
    for (const std::string& candidate : css::split(find(rule, "src"), ',')) {
      const auto words = css::split(candidate, ' ');
      const auto call = words.empty() ? std::nullopt : css::asCall(words[0]);
      if (family.empty() || !call)
        continue;
      try {
        if (call->name == "local")
          families_[css::lower(family)] = assets_.family({css::unquote(call->arguments), "\x01"});
        else if (call->name == "url")
          families_[css::lower(family)] = assets_.fontFace(css::unquote(call->arguments), family, css::lower(find(rule, "font-style")), css::lower(find(rule, "font-weight")));
        else
          continue;
        return;
      } catch (const Unsupported& problem) {
        reason = problem.what();
      }
    }
    note(Kind::Dropped, source, rule.line, "@font-face", "font-family", family, reason);
  }

  // In front of the theme, which may set the same itself.
  void addMissing(size_t at)
  {
    const auto sets = [&](const auto& selects, const auto& declares) {
      return std::any_of(items_.begin() + static_cast<std::ptrdiff_t>(at), items_.end(), [&](const Item& item) {
        return item.rule && !item.native && std::any_of(item.rule->selectors.begin(), item.rule->selectors.end(), selects) &&
               std::any_of(item.rule->declarations.begin(), item.rule->declarations.end(), declares);
      });
    };
    std::string css;
    for (const Follower& follower : kFollowers)
      if (sets([](const css::Selector& s) { return s.root; }, [&](const Declaration& d) { return d.name == follower.leader; }))
        css += std::string(":root { ") + follower.variable + ": var(" + follower.leader + "); } ";
    for (const std::string card : kFormerCards)
      if (sets([&](const css::Selector& s) { return s.rcss.ends_with(card); }, [](const Declaration& d) { return d.name.starts_with("background"); }))
        css += card + " { padding: var(--sp-4) var(--sp-5); border-radius: var(--r-lg); } ";
    for (const FormerUse& use : kFormerUses)
      if (sets([](const css::Selector& s) { return s.root; }, [&](const Declaration& d) { return d.name == use.variable; }))
        css += std::string(use.css) + " ";
    if (css.empty())
      return;
    const size_t end = items_.size();
    addSheet({"", "", css, false}, {}, 0);
    std::rotate(items_.begin() + static_cast<std::ptrdiff_t>(at), items_.begin() + static_cast<std::ptrdiff_t>(end), items_.end());
  }

  // --- native sheets ---------------------------------------------------------

  void addNative(const ThemeSource& source, const std::vector<Rule>& rules, int depth)
  {
    for (const Rule& rule : rules) {
      if (css::lower(rule.prelude).starts_with("@import")) {
        import(source, rule, {}, depth);
      } else if (css::lower(rule.prelude) == "@font-face") {
        addFontFace(source, rule);
      } else {
        at(source, rule.line);
        Item item;
        item.native = true;
        // Only those on <body> can be known in advance.
        if (setsVariables(rule) && rule.prelude.size() <= kMaxSelector && css::lower(rule.prelude).starts_with("body"))
          item.rule = StyleRule{&source, rule.prelude, css::mapSelectors(rule.prelude, &work_), {}, rule.declarations, rule.line};
        if (!input_.variablesOnly)
          item.text = native(source, rule, item.selectorCost);
        items_.push_back(std::move(item));
      }
    }
  }

  std::string native(const ThemeSource& source, const Rule& rule, size_t& cost)
  {
    if (!rule.block)
      return rule.prelude + ";\n";
    cost += selectorCost(rule.prelude);
    std::string out = rule.prelude + " {";
    for (const Declaration& declaration : rule.declarations) {
      if (declaration.name.starts_with("--icon-"))
        continue;
      try {
        out += " " + declaration.name + ": " + nativeValue(declaration) + ";";
        // RmlUi resolves these in any order, whichever rule is more specific.
        if (declaration.value.find("var(") != std::string::npos && Rml::StyleSheetSpecification::GetShorthandId(declaration.name) != Rml::ShorthandId::Invalid)
          note(Kind::Approximated, source, declaration.line, rule.prelude, declaration.name, declaration.value,
               "A shorthand with var() may lose against the app's own styles. Set each side by itself, as in border-top-color.");
      } catch (const Unsupported& problem) {
        note(Kind::Dropped, source, declaration.line, rule.prelude, declaration.name, declaration.value, problem.what());
      }
    }
    for (const Rule& inner : rule.rules)
      out += "\n" + native(source, inner, cost);
    return out + " }\n";
  }

  std::string nativeValue(const Declaration& declaration)
  {
    if (const auto family = families_.find(css::lower(css::unquote(declaration.value)));
        family != families_.end() && (declaration.name == "font-family" || declaration.name.starts_with("--font")))
      return family->second;
    // url("...") stands for the path of a file of the theme.
    std::string out;
    const std::string& value = declaration.value;
    for (size_t i = 0; i < value.size();) {
      if (value[i] == '"') {
        const size_t end = css::skipGroup(value, i);
        out += value.substr(i, end - i);
        i = end;
      } else if (css::lower(std::string_view(value).substr(i, 4)) == "url(") {
        const size_t end = css::skipGroup(value, i + 3);
        out += css::quote(assets_.picture(css::unquote(css::groupContents(value, i + 3)), {}));
        i = end;
      } else {
        out += value[i++];
      }
    }
    return out;
  }

  // --- variables -------------------------------------------------------------

  bool applies(const css::Selector& selector) const
  {
    if (!selector.root)
      return false;
    for (const auto& [name, value] : selector.rootAttributes) {
      const auto found = input_.attributes.find(name);
      if (found == input_.attributes.end() || (value != "*" && value != found->second))
        return false;
    }
    return true;
  }

  void findVariables()
  {
    struct Winner {
      bool important = false;
      int specificity = -1;
      const ThemeSource* source = nullptr;
      Declaration declaration;
    };
    std::map<std::string, Winner> winners;
    root_ = base_;
    for (const auto& item : items_) {
      if (!item.rule)
        continue;
      const StyleRule& rule = *item.rule;
      at(*rule.source, rule.line);
      work_.spend(64 * (1 + rule.selectors.size() + rule.declarations.size()));
      int specificity = -1;
      bool root = true;
      for (const css::Selector& selector : rule.selectors) {
        if (applies(selector))
          specificity = std::max(specificity, selector.specificity);
        root = root && selector.root;
      }
      bool always = true;
      for (const std::string& condition : rule.media) {
        work_.spend(400 + 16 * condition.size());
        try {
          bool matches = false;
          const auto mapped = css::mapMedia(condition, matches);
          always = always && std::find(mapped.begin(), mapped.end(), "") != mapped.end();
        } catch (const Unsupported&) {
          always = false;
        }
      }
      for (const Declaration& declaration : rule.declarations) {
        if (!declaration.name.starts_with("--"))
          continue;
        if (!root || !always)
          elsewhere_.insert(declaration.name);
        if (specificity < 0 || !always)
          continue;
        // The app has a value of its own for this.
        if (rule.source == defaults_ && base_.count(declaration.name))
          continue;
        Winner& winner = winners[declaration.name];
        if (declaration.important < winner.important || (declaration.important == winner.important && specificity < winner.specificity))
          continue;
        winner = {declaration.important, specificity, rule.source, declaration};
        root_[declaration.name] = declaration.value;
      }
    }

    for (const auto& [name, winner] : winners) {
      if (!name.starts_with("--icon-"))
        continue;
      const std::string& value = winner.declaration.value;
      at(*winner.source, winner.declaration.line);
      try {
        const auto call = css::asCall(css::resolve(value, scope(nullptr)));
        if (!call || call->name != "url")
          throw Unsupported("An icon needs the url() of a picture.");
        const std::string file = css::iconFile(std::string_view(name).substr(7));
        if (file.empty())
          throw Unsupported("This app does not use this icon.");
        assets_.icon(file, css::unquote(call->arguments));
        if (const std::string other = css::iconVariant(file); !other.empty())
          assets_.icon(other, css::unquote(call->arguments));
      } catch (const Unsupported& problem) {
        note(Kind::Dropped, *winner.source, winner.declaration.line, "", name, value, problem.what());
      }
    }

    // A variable that cannot be worked out takes those that use it along, and so
    // does a picture.
    for (const auto& [name, value] : root_) {
      if (name.starts_with("--icon-"))
        continue;
      if (const auto winner = winners.find(name); winner != winners.end())
        at(*winner->second.source, winner->second.declaration.line);
      try {
        if (css::lower(css::resolve(value, scope(nullptr))).find("url(") != std::string::npos)
          broken_.insert(name);
      } catch (const Unsupported&) {
        broken_.insert(name);
      }
    }
    for (const auto& [name, value] : root_)
      if (!name.starts_with("--icon-") && !broken_.count(name))
        variables(name, value);
  }

  // --- writing ---------------------------------------------------------------

  css::Surroundings surroundings(const css::Variables* own, css::Part part)
  {
    css::Surroundings around;
    around.scope = scope(own);
    around.part = part;
    around.picture = [this](const std::string& address, PictureSize size) { return assets_.picture(address, size); };
    around.font = [this](const std::vector<std::string>& names) {
      for (const std::string& name : names)
        if (const auto own = families_.find(css::lower(name)); own != families_.end())
          return own->second;
      return assets_.family(names);
    };
    around.accepts = input_.accepts;
    return around;
  }

  std::string writeDeclarations(const StyleRule& rule, const std::vector<Declaration>& declarations, css::Part part, bool important)
  {
    css::Variables own;
    for (const Declaration& declaration : declarations)
      if (declaration.name.starts_with("--"))
        own[declaration.name] = declaration.value;
    std::vector<css::Problem> problems;
    const bool root = std::all_of(rule.selectors.begin(), rule.selectors.end(), [](const css::Selector& s) { return s.root; });
    const auto properties = css::translateDeclarations(declarations, surroundings(root ? nullptr : &own, part), problems);
    if (!important)
      for (const css::Problem& problem : problems)
        note(static_cast<Kind>(problem.kind), *rule.source, problem.declaration->line, rule.selector, problem.declaration->name, problem.declaration->value, problem.reason);
    std::string out;
    for (const css::Property& property : properties)
      if (property.important == important)
        out += " " + property.name + ": " + property.value + ";";
    return out;
  }

  static std::string selectorList(const std::vector<css::Selector>& selectors, css::Part part, const char* boost)
  {
    std::string out;
    for (const css::Selector& selector : selectors)
      if (selector.part == part)
        out += (out.empty() ? "" : ", ") + selector.rcss + boost;
    return out;
  }

  void writeRule(const StyleRule& rule)
  {
    at(*rule.source, rule.line);
    // Every way in which all the conditions can hold.
    std::vector<std::string> conditions = {""};
    for (const std::string& query : rule.media) {
      work_.spend(400 + 16 * query.size());
      std::vector<std::string> alternatives;
      try {
        bool matches = false;
        alternatives = css::mapMedia(query, matches);
      } catch (const Unsupported& problem) {
        note(Kind::Dropped, *rule.source, rule.line, "@media " + query, "", "", problem.what());
        return;
      }
      std::vector<std::string> combined;
      for (const std::string& outer : conditions)
        for (const std::string& inner : alternatives)
          if (combined.size() < 16)
            combined.push_back(outer.empty() || inner.empty() ? outer + inner : outer + " and " + inner);
      conditions = std::move(combined);
    }

    std::vector<Declaration> declarations = rule.declarations;
    // Set by the app already, or an icon, which is a file here.
    const bool root = std::any_of(rule.selectors.begin(), rule.selectors.end(), [](const css::Selector& s) { return s.root; });
    std::erase_if(declarations, [&](const Declaration& d) { return (rule.source == defaults_ && base_.count(d.name)) || (root && d.name.starts_with("--icon-")); });

    std::string text;
    size_t cost = 0;
    for (const css::Part part : {css::Part::Normal, css::Part::Window, css::Part::Timeline}) {
      const std::string selectors = selectorList(rule.selectors, part, "");
      if (selectors.empty())
        continue;
      if (const std::string plain = writeDeclarations(rule, declarations, part, false); !plain.empty()) {
        text += selectors + " {" + plain + " }\n";
        cost += selectorCost(selectors);
      }
      if (std::any_of(declarations.begin(), declarations.end(), [](const Declaration& d) { return d.important; }))
        if (const std::string important = writeDeclarations(rule, declarations, part, true); !important.empty()) {
          // RCSS has no "!important", but more specific selectors win too.
          text += selectorList(rule.selectors, part, ":not(#_):not(#_)") + " {" + important + " }\n";
          cost += selectorCost(selectors);
        }
    }
    std::string floating;
    for (const css::Selector& selector : rule.selectors)
      if (!selector.floating.empty())
        floating += (floating.empty() ? "" : ", ") + selector.floating;
    if (!floating.empty()) {
      std::erase_if(declarations, [](const Declaration& d) { return !d.name.starts_with("--"); });
      if (const std::string variables = writeDeclarations(rule, declarations, css::Part::Normal, false); !variables.empty()) {
        text += floating + " {" + variables + " }\n";
        cost += selectorCost(floating);
      }
    }
    if (text.empty())
      return;
    for (const std::string& condition : conditions)
      append(condition.empty() ? text : "@media " + condition + " {\n" + text + "}\n", cost);
  }

  struct Keyframes {
    const ThemeSource* source;
    std::string name;
    Rule rule;
  };

  void writeKeyframes(const Keyframes& keyframes)
  {
    at(*keyframes.source, keyframes.rule.line);
    std::string text = "@keyframes " + keyframes.name + " {\n";
    for (const Rule& frame : keyframes.rule.rules) {
      StyleRule shape;
      shape.source = keyframes.source;
      shape.selector = "@keyframes " + keyframes.name;
      text += css::lower(frame.prelude) + " {" + writeDeclarations(shape, frame.declarations, css::Part::Normal, false) + " }\n";
    }
    append(text + "}\n", 0);
  }

  const TranslatorInput& input_;
  ThemeAssets& assets_;
  css::Work ownWork_;
  css::Work& work_;
  Translation out_;
  std::set<ThemeNote> noted_;
  size_t selectorCost_ = 0;
  std::string file_;
  int line_ = 0;
  std::vector<std::unique_ptr<ThemeSource>> sources_;
  const ThemeSource* defaults_ = nullptr;
  std::vector<std::string> importing_; // addresses of the sheets around this one
  std::vector<Item> items_;
  std::vector<Keyframes> keyframes_;
  css::Variables base_, root_;
  // The first two are set by the editor.
  std::set<std::string> elsewhere_ = {"--track-color", "--editor-timeline-h"}, broken_;
  std::map<std::string, std::string> families_; // of the theme's own fonts, by lower case name
};

} // namespace

const char* toString(ThemeNote::Kind kind)
{
  return kind == Kind::Dropped ? "dropped" : kind == Kind::Approximated ? "approximated" : "ignored";
}

Translation translateTheme(const TranslatorInput& input, ThemeAssets& assets) { return Translator(input, assets).run(); }

bool acceptsProperty(const std::string& name, const std::string& value)
{
  Rml::PropertyDictionary parsed;
  return Rml::StyleSheetSpecification::ParsePropertyDeclaration(parsed, name, value);
}

} // namespace shard::ui::themes
