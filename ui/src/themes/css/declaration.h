// Turns the declarations of one CSS rule into RCSS: shorthands taken apart,
// backgrounds as decorators, names RmlUi knows.
#pragma once

#include "themes/css/selector.h"
#include "themes/css/syntax.h"
#include "themes/css/value.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace shard::ui::themes::css {

struct Property {
  std::string name, value;
  bool important = false;
};

struct Problem {
  enum class Kind {
    Dropped,      // has no effect
    Approximated, // looks a little different
    Ignored       // is about browsers; nothing is missing without it
  } kind = Kind::Dropped;
  const Declaration* declaration = nullptr;
  std::string reason;
};

// What a rule may refer to.
struct Surroundings {
  Scope scope;
  Part part = Part::Normal;
  // The path of a picture for a decorator. Throws Unsupported.
  std::function<std::string(const std::string& address, PictureSize size)> picture;
  // The first of these font families that can be used.
  std::function<std::string(const std::vector<std::string>& families)> font;
  // Whether RmlUi can read a value that has no var() any more. May be empty.
  std::function<bool(const std::string& name, const std::string& value)> accepts;
};

std::vector<Property> translateDeclarations(const std::vector<Declaration>& declarations, const Surroundings& around, std::vector<Problem>& problems);

} // namespace shard::ui::themes::css
