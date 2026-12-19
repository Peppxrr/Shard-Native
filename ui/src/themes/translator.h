// Turns the style sheets of a theme into one RCSS sheet for this app, and says
// what could not be taken over.
#pragma once

#include "themes/css/value.h"

#include <compare>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::themes {

using css::PictureSize;

// Something in a theme that looks different here.
struct ThemeNote {
  enum class Kind {
    Dropped,      // has no effect
    Approximated, // looks a little different
    Ignored       // is about browsers; nothing is missing without it
  } kind = Kind::Dropped;
  std::string file; // below the Themes folder, or a web address
  int line = 0;
  std::string selector, property, value; // empty if it is not about these
  std::string reason;

  auto operator<=>(const ThemeNote&) const = default;
};
const char* toString(ThemeNote::Kind kind); // "dropped"

// Where pictures, fonts and further style sheets come from. Addresses are
// complete: "shard-theme://local/My%20theme/star.svg", "https://..." or "data:...".
// Every function throws css::Unsupported if there is nothing to use.
class ThemeAssets {
public:
  virtual ~ThemeAssets() = default;
  virtual std::string sheet(const std::string& address) = 0;
  // The path to use in RCSS.
  virtual std::string picture(const std::string& address, css::PictureSize size) = 0;
  // Replaces an icon of the app.
  virtual void icon(const std::string& file, const std::string& address) = 0;
  // Loads a font file and returns the family name to use for it.
  virtual std::string fontFace(const std::string& address, const std::string& family, const std::string& style, const std::string& weight) = 0;
  // The first family that can be used.
  virtual std::string family(const std::vector<std::string>& names) = 0;
};

struct ThemeSource {
  std::string file;    // for notes
  std::string address; // relative addresses start here
  std::string text;
  bool native = false; // RCSS, used as it is
};

struct TranslatorInput {
  std::string base;                              // the app's own sheets with variables
  std::vector<ThemeSource> sources;              // in the order they apply
  std::map<std::string, std::string> attributes; // of <body>, such as data-theme-compact
  // Whether RmlUi can read a value. See acceptsProperty().
  std::function<bool(const std::string& name, const std::string& value)> accepts;
  // What the theme may cost; null for the usual limit.
  css::Work* work = nullptr;
  bool variablesOnly = false; // leaves out everything that does not decide about them
};

struct Translation {
  std::string rcss;
  std::vector<ThemeNote> notes;
  css::Variables variables; // of <body>, converted to RCSS and without var()
  bool complete = true;     // false if a limit ended it, which is the last of the notes
};

Translation translateTheme(const TranslatorInput& input, ThemeAssets& assets);

// Asks RmlUi, which has to be initialised.
bool acceptsProperty(const std::string& name, const std::string& value);

} // namespace shard::ui::themes
