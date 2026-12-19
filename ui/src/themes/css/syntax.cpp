#include "themes/css/syntax.h"

#include "services/text.h"

#include <algorithm>
#include <cctype>

namespace shard::ui::themes::css {

namespace {

constexpr int kMaxNesting = 16;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

bool startsWithWord(std::string_view text, size_t at, std::string_view word)
{
  if (at + word.size() > text.size())
    return false;
  for (size_t i = 0; i < word.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(text[at + i])) != word[i])
      return false;
  return true;
}

size_t skipString(std::string_view text, size_t open)
{
  for (size_t i = open + 1; i < text.size(); ++i) {
    if (text[i] == '\\')
      ++i;
    else if (text[i] == text[open])
      return i + 1;
  }
  return text.size();
}

// url(...) without quotes may hold anything up to its bracket.
bool isAddress(std::string_view text, size_t open)
{
  if (open < 3 || !startsWithWord(text, open - 3, "url") || (open > 3 && isNameCharacter(text[open - 4])))
    return false;
  while (++open < text.size() && isSpace(text[open])) {
  }
  return open < text.size() && text[open] != '"' && text[open] != '\'';
}

size_t skipAddress(std::string_view text, size_t open)
{
  for (size_t i = open + 1; i < text.size(); ++i) {
    if (text[i] == '\\')
      ++i;
    else if (text[i] == ')')
      return i + 1;
  }
  return text.size();
}

class Parser {
public:
  explicit Parser(std::string_view text) : text_(text) {}

  // Until the end of the text, or the "}" of the block around it.
  void readBlock(Rule& into, int depth)
  {
    while (at_ < text_.size()) {
      std::string part;
      const int line = skipSpace();
      const char end = readPart(part);
      part = trim(part);
      if (end == '{' && depth >= kMaxNesting) {
        at_ = skipGroup(text_, at_ - 1);
      } else if (end == '{') {
        Rule rule;
        rule.prelude = part;
        rule.line = line;
        readBlock(rule, depth + 1);
        into.rules.push_back(std::move(rule));
      } else {
        if (part.starts_with('@'))
          into.rules.push_back({.prelude = part, .block = false, .line = line, .declarations = {}, .rules = {}});
        else if (!part.empty())
          readDeclaration(into, part, line);
        if (end == '}' && depth > 0)
          return;
      }
    }
  }

private:
  int skipSpace()
  {
    for (; at_ < text_.size(); ++at_) {
      if (text_.substr(at_, 2) == "/*") {
        skipComment();
        --at_;
      } else if (text_[at_] == '\n') {
        ++line_;
      } else if (!isSpace(text_[at_])) {
        break;
      }
    }
    return line_;
  }

  void skipComment()
  {
    const size_t close = text_.find("*/", at_ + 2);
    const size_t end = close == std::string_view::npos ? text_.size() : close + 2;
    line_ += static_cast<int>(std::count(text_.begin() + static_cast<std::ptrdiff_t>(at_), text_.begin() + static_cast<std::ptrdiff_t>(end), '\n'));
    at_ = end;
  }

  // Reads up to and over "{", ";" or "}" outside of brackets and returns it.
  char readPart(std::string& out)
  {
    while (at_ < text_.size()) {
      const char c = text_[at_];
      if (text_.substr(at_, 2) == "/*") {
        skipComment();
        out += ' ';
        continue;
      }
      if (c == '{' || c == ';' || c == '}') {
        ++at_;
        return c;
      }
      const size_t end = c == '(' || c == '[' || c == '"' || c == '\'' ? skipGroup(text_, at_) : at_ + 1;
      for (; at_ < end; ++at_) {
        line_ += text_[at_] == '\n';
        out += text_[at_];
      }
    }
    return 0;
  }

  static void readDeclaration(Rule& into, const std::string& part, int line)
  {
    const size_t colon = part.find(':');
    if (colon == std::string::npos)
      return;
    Declaration declaration;
    declaration.name = trim(std::string_view(part).substr(0, colon));
    declaration.value = trim(std::string_view(part).substr(colon + 1));
    declaration.line = line;
    if (!declaration.name.starts_with("--"))
      declaration.name = lower(declaration.name);
    if (const size_t mark = declaration.value.rfind('!'); mark != std::string::npos &&
                                                         lower(trim(std::string_view(declaration.value).substr(mark + 1))) == "important") {
      declaration.important = true;
      declaration.value = trim(std::string_view(declaration.value).substr(0, mark));
    }
    if (!declaration.name.empty() && !declaration.value.empty())
      into.declarations.push_back(std::move(declaration));
  }

  std::string_view text_;
  size_t at_ = 0;
  int line_ = 1;
};

} // namespace

std::vector<Rule> parse(std::string_view text)
{
  if (text.starts_with("\xEF\xBB\xBF"))
    text.remove_prefix(3);
  Rule all;
  Parser(text).readBlock(all, 0);
  return std::move(all.rules);
}

std::string trim(std::string_view text)
{
  while (!text.empty() && isSpace(text.front()))
    text.remove_prefix(1);
  while (!text.empty() && isSpace(text.back()))
    text.remove_suffix(1);
  return std::string(text);
}

std::string lower(std::string_view text)
{
  std::string out(text);
  for (char& c : out)
    c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  return out;
}

bool isNameCharacter(char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || static_cast<unsigned char>(c) >= 0x80;
}

// A loop and not recursion: a file may open a million brackets.
size_t skipGroup(std::string_view text, size_t open)
{
  if (text[open] == '"' || text[open] == '\'')
    return skipString(text, open);
  std::string closers;
  for (size_t i = open; i < text.size();) {
    const char c = text[i];
    if (c == '"' || c == '\'') {
      i = skipString(text, i);
    } else if (c == '(' && isAddress(text, i)) {
      i = skipAddress(text, i);
      if (closers.empty())
        return i;
    } else if (c == '(' || c == '[' || c == '{') {
      closers += c == '(' ? ')' : c == '[' ? ']' : '}';
      ++i;
    } else if (!closers.empty() && c == closers.back()) {
      ++i;
      closers.pop_back();
      if (closers.empty())
        return i;
    } else {
      i += c == '\\' ? 2 : 1;
    }
  }
  return text.size();
}
std::string_view groupContents(std::string_view text, size_t open)
{
  const size_t end = skipGroup(text, open);
  const char close = text[open] == '(' ? ')' : text[open] == '[' ? ']' : text[open] == '{' ? '}' : text[open];
  const bool closed = end > open + 1 && text[end - 1] == close;
  return text.substr(open + 1, end - open - 1 - (closed ? 1 : 0));
}

std::vector<std::string> split(std::string_view text, char separator)
{
  std::vector<std::string> parts;
  size_t start = 0;
  auto add = [&](size_t end) {
    std::string part = trim(text.substr(start, end - start));
    if (separator != ' ' || !part.empty())
      parts.push_back(std::move(part));
  };
  size_t i = 0;
  while (i < text.size()) {
    const char c = text[i];
    if (separator == ' ' ? isSpace(c) : c == separator) {
      add(i);
      start = ++i;
    } else if (c == '\\') {
      i += 2;
    } else if (c == '(' || c == '[' || c == '{' || c == '"' || c == '\'') {
      i = skipGroup(text, i);
    } else {
      ++i;
    }
  }
  add(text.size());
  return parts;
}

std::optional<Call> asCall(std::string_view text)
{
  size_t open = 0;
  while (open < text.size() && isNameCharacter(text[open]))
    ++open;
  if (open == 0 || open >= text.size() || text[open] != '(' || text.back() != ')' || skipGroup(text, open) != text.size())
    return std::nullopt;
  return Call{lower(text.substr(0, open)), trim(text.substr(open + 1, text.size() - open - 2))};
}

std::string unquote(std::string_view text)
{
  std::string trimmed = trim(text);
  std::string_view in = trimmed;
  if (in.size() >= 2 && (in.front() == '"' || in.front() == '\'') && in.back() == in.front())
    in = in.substr(1, in.size() - 2);
  std::string out;
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] != '\\' || i + 1 == in.size()) {
      out += in[i];
      continue;
    }
    ++i;
    if (in[i] == '\n')
      continue;
    if (!std::isxdigit(static_cast<unsigned char>(in[i]))) {
      out += in[i];
      continue;
    }
    char32_t point = 0;
    size_t end = i;
    for (; end < in.size() && end < i + 6 && std::isxdigit(static_cast<unsigned char>(in[end])); ++end)
      point = point * 16 + static_cast<char32_t>(std::stoi(std::string(1, in[end]), nullptr, 16));
    services::appendCodePoint(out, point == 0 || point > 0x10FFFF || (point >= 0xD800 && point < 0xE000) ? U'\uFFFD' : point);
    i = end < in.size() && isSpace(in[end]) ? end : end - 1;
  }
  return out;
}

std::string quote(std::string_view text)
{
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\')
      out += '\\';
    if (c != '\n' && c != '\r')
      out += c;
  }
  return out + '"';
}

} // namespace shard::ui::themes::css
