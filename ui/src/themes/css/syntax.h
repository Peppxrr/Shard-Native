// Splits CSS text into rules and values into parts. Knows strings, comments,
// url() and nesting, and nothing about what a property means.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace shard::ui::themes::css {

struct Declaration {
  std::string name; // lower case, except for custom properties
  std::string value;
  bool important = false;
  int line = 0;
};

struct Rule {
  std::string prelude; // ".btn:hover", "@media (min-width: 900px)" or "@import ..."
  bool block = true;   // false for at-rules that end in ";"
  int line = 0;
  std::vector<Declaration> declarations;
  std::vector<Rule> rules; // inside @media, or nested
};

// Like a browser, never fails: what cannot be read is left out, and blocks that
// were not closed end with the file.
std::vector<Rule> parse(std::string_view text);

std::string trim(std::string_view text);
std::string lower(std::string_view text);
bool isNameCharacter(char c);

// Splits outside of quotes and brackets, and trims the parts. A space stands
// for any white space and gives no empty parts.
std::vector<std::string> split(std::string_view text, char separator);

// The position after the bracket or quote that closes the one at `open`.
size_t skipGroup(std::string_view text, size_t open);
// What is between them. The closing one may be missing at the end of the text.
std::string_view groupContents(std::string_view text, size_t open);

// "name(arguments)" covering all of `text`.
struct Call {
  std::string name; // lower case
  std::string arguments;
};
std::optional<Call> asCall(std::string_view text);

// Contents of a quoted string or a plain word, with CSS escapes decoded.
std::string unquote(std::string_view text);
std::string quote(std::string_view text);

} // namespace shard::ui::themes::css
