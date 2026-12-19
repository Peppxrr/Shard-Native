// Turns CSS values into RCSS values: px into dp, every colour into hex, calc()
// into its result, gradients into RmlUi's notation. var() stays where RmlUi can
// resolve it and is looked up where the value has to be known now.
#pragma once

#include "themes/css/work.h"

#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace shard::ui::themes::css {

// The reason, for the theme's author.
struct Unsupported : std::runtime_error {
  using std::runtime_error::runtime_error;
};

using Variables = std::map<std::string, std::string>; // "--accent" -> CSS text

// What var() means at some place in the theme.
struct Scope {
  const Variables* root = nullptr;                // as on <body>
  const Variables* own = nullptr;                 // declared in the same rule
  const std::set<std::string>* elsewhere = nullptr; // set by other rules or the app: only known while drawing
  const std::set<std::string>* broken = nullptr;  // declared, but could not be translated
  std::vector<std::string>* approximations = nullptr; // what came out slightly different
  Work* work = nullptr;                           // is charged for everything below

  const std::string* find(const std::string& name) const;
  void approximate(std::string reason) const;
  void spend(size_t amount) const
  {
    if (work)
      work->spend(amount);
  }
};

// How large a picture is drawn, in dp. 0 means its own size, or in proportion.
struct PictureSize {
  double width = 0, height = 0;
  bool stretched = false; // it will be scaled to the element
};

// All functions below throw Unsupported, and TooMuchWork.

// Replaces every var() by its CSS text.
std::string resolve(std::string_view css, const Scope& scope);
// Replaces only the variables that stand for several words or a picture, such
// as "1px solid red", so that a shorthand can be taken apart.
std::string expand(std::string_view css, const Scope& scope);

// Anything but pictures and fonts.
std::string convert(std::string_view css, const Scope& scope);
// Replaces the var() left in a converted value, for checking the result.
std::string substitute(std::string_view rcss, const Scope& scope);

bool isGradient(std::string_view function);
// "linear-gradient(...)" for a decorator.
std::string convertGradient(std::string_view css, const Scope& scope);

// "right 10%", "top", "50% 0" as x and y.
std::pair<std::string, std::string> convertPosition(const std::vector<std::string>& words, const Scope& scope);

// "ease-out", "cubic-bezier(...)" as one of RmlUi's curves; empty if it is none.
std::string convertTiming(std::string_view css);
bool isTime(std::string_view css);   // "160ms"
bool isLength(std::string_view css); // "4px", "0", "50%"

} // namespace shard::ui::themes::css
