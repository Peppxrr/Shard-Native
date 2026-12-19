#include "themes/layout.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace shard::ui::themes {

namespace {

constexpr int kMaxDepth = 32;
constexpr int kMaxElements = 500;

struct Part {
  const char* name;
  const char* attribute; // finds it in the app's document
  const char* value;
  bool required;
  bool bound; // shows data of the app
};
constexpr Part kParts[] = {
    {"brand", "class", "brand", false, true},
    {"navigation", "data-shard-component", "navigation", true, true},
    {"statusbar", "data-shard-slot", "statusbar", false, true},
    {"content", "data-shard-slot", "content", true, false},
    {"window-controls", "data-shard-slot", "window-controls", true, false},
};

[[noreturn]] void fail(const std::string& reason) { throw std::runtime_error("layout.rml: " + reason); }

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool isName(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'; }

struct Tag {
  std::string name; // empty: text
  std::string text;
  std::vector<std::pair<std::string, std::string>> attributes; // values as written
  bool opens = false, closes = false;                          // both: <img/>
  size_t begin = 0, end = 0;

  const std::string* attribute(std::string_view wanted) const
  {
    for (const auto& [key, value] : attributes)
      if (key == wanted)
        return &value;
    return nullptr;
  }
};

// Splits RML into tags and the text between them.
std::vector<Tag> readTags(const std::string& rml)
{
  std::vector<Tag> tags;
  size_t at = 0;
  while (at < rml.size()) {
    if (rml[at] != '<') {
      const size_t end = std::min(rml.find('<', at), rml.size());
      Tag text;
      text.text = rml.substr(at, end - at);
      text.begin = at;
      text.end = at = end;
      tags.push_back(std::move(text));
      continue;
    }
    if (rml.compare(at, 4, "<!--") == 0) {
      const size_t end = rml.find("-->", at + 4);
      at = end == std::string::npos ? rml.size() : end + 3;
      continue;
    }
    Tag tag;
    tag.begin = at++;
    tag.opens = !(at < rml.size() && rml[at] == '/');
    tag.closes = !tag.opens;
    at += tag.closes;
    while (at < rml.size() && isName(rml[at]))
      tag.name += static_cast<char>(std::tolower(static_cast<unsigned char>(rml[at++])));
    if (tag.name.empty())
      fail("there is a \"<\" that starts no element.");
    for (;;) {
      while (at < rml.size() && isSpace(rml[at]))
        ++at;
      if (at >= rml.size())
        fail("<" + tag.name + "> is not closed.");
      if (rml[at] == '>') {
        ++at;
        break;
      }
      if (rml[at] == '/' && at + 1 < rml.size() && rml[at + 1] == '>') {
        tag.closes = true;
        at += 2;
        break;
      }
      std::string key, value;
      while (at < rml.size() && isName(rml[at]))
        key += static_cast<char>(std::tolower(static_cast<unsigned char>(rml[at++])));
      if (key.empty())
        fail("<" + tag.name + "> cannot be read.");
      if (at < rml.size() && rml[at] == '=') {
        const char quote = ++at < rml.size() ? rml[at] : '\0';
        const size_t end = quote == '"' || quote == '\'' ? rml.find(quote, at + 1) : std::string::npos;
        if (end == std::string::npos)
          fail("the value of " + key + " needs quotes.");
        value = rml.substr(at + 1, end - at - 1);
        at = end + 1;
      }
      tag.attributes.emplace_back(std::move(key), std::move(value));
    }
    tag.end = at;
    tags.push_back(std::move(tag));
  }
  return tags;
}

// Text of an element with everything in it, from the app's own document.
std::string cutElement(const std::string& rml, const std::vector<Tag>& tags, const Part& part)
{
  for (size_t i = 0; i < tags.size(); ++i) {
    const std::string* value = tags[i].attribute(part.attribute);
    if (!value || *value != part.value)
      continue;
    int depth = 0;
    for (size_t k = i; k < tags.size(); ++k) {
      if (tags[k].name.empty())
        continue;
      depth += (tags[k].opens ? 1 : 0) - (tags[k].closes ? 1 : 0);
      if (depth == 0) {
        std::string out = rml.substr(tags[i].begin, tags[k].end - tags[i].begin);
        if (part.bound && !tags[i].attribute("data-model"))
          out.insert(1 + tags[i].name.size(), " data-model=\"shell\"");
        return out;
      }
    }
  }
  throw std::runtime_error(std::string("The window has no part \"") + part.name + "\".");
}

std::string escape(std::string_view text)
{
  std::string out;
  for (const char c : text) {
    if (c == '"')
      out += "&quot;";
    else if (c == '<')
      out += "&lt;";
    else if (c == '>')
      out += "&gt;";
    else
      out += c;
  }
  return out;
}

bool isBox(std::string_view name) { return name == "div" || name == "span" || name == "p" || name == "h1" || name == "h2" || name == "h3"; }

std::string writeAttributes(const Tag& tag, const std::function<std::string(const std::string&)>& picture)
{
  std::string out;
  for (const auto& [key, value] : tag.attributes) {
    if (value.find("{{") != std::string::npos)
      fail("data of the app cannot be shown.");
    const bool region = key == "data-app-region" && (value == "drag" || value == "no-drag");
    if (key == "src" && tag.name == "img")
      out += " src=\"" + escape(picture(value)) + "\"";
    else if (key == "class" || region || (key == "name" && tag.name == "shard-icon"))
      out += " " + key + "=\"" + escape(value) + "\"";
    else
      fail("<" + tag.name + "> cannot have the attribute " + key + ".");
  }
  return out;
}

} // namespace

std::string composeShell(const std::string& shell, const std::string& layout, const std::function<std::string(const std::string& address)>& picture)
{
  const std::vector<Tag> own = readTags(shell);
  std::map<std::string, int> used;
  std::vector<std::string> open;
  std::string body;
  int count = 0;
  bool finished = false;
  for (const Tag& tag : readTags(layout)) {
    if (tag.name.empty()) {
      const bool blank = std::all_of(tag.text.begin(), tag.text.end(), isSpace);
      if (!blank && (open.size() < 2 || tag.text.find('{') != std::string::npos))
        fail("text has to be inside of an element and cannot show data of the app.");
      body += blank ? " " : escape(tag.text);
      continue;
    }
    if (++count > kMaxElements)
      fail("there are too many elements.");
    if (finished)
      fail("there can only be one <layout>.");
    if (open.empty()) {
      if (tag.name != "layout" || !tag.opens || tag.closes)
        fail("the first element has to be <layout>.");
      open.push_back(tag.name);
      continue;
    }
    if (!tag.opens) {
      if (tag.name != open.back())
        fail("</" + tag.name + "> closes <" + open.back() + ">.");
      open.pop_back();
      finished = open.empty();
      if (!finished)
        body += "</" + tag.name + ">";
      continue;
    }
    if (tag.name == "part") {
      const std::string* name = tag.attribute("name");
      const Part* part = nullptr;
      for (const Part& candidate : kParts)
        if (name && *name == candidate.name)
          part = &candidate;
      if (!part || !tag.closes)
        fail("a part looks like <part name=\"navigation\"/>; there are brand, navigation, statusbar, content and window-controls.");
      if (used[part->name]++)
        fail(std::string("the part ") + part->name + " is there twice.");
      body += cutElement(shell, own, *part);
      continue;
    }
    if (!isBox(tag.name) && tag.name != "img" && tag.name != "shard-icon")
      fail("<" + tag.name + "> cannot be used.");
    if (open.size() >= kMaxDepth)
      fail("the elements are nested too deeply.");
    body += "<" + tag.name + writeAttributes(tag, picture) + (tag.closes ? "/>" : ">");
    if (!tag.closes)
      open.push_back(tag.name);
  }
  if (!finished)
    fail(open.empty() ? "it is empty." : "<" + open.back() + "> is not closed.");
  for (const Part& part : kParts)
    if (part.required && !used[part.name])
      fail(std::string("the part ") + part.name + " is missing.");

  // Everything inside of #app is replaced, except for the two layers of it that
  // themes know as ::before and ::after.
  body = "<div class=\"backdrop backdrop--before\"></div>" + body + "<div class=\"backdrop backdrop--after\"></div>";
  for (size_t i = 0; i < own.size(); ++i) {
    const std::string* id = own[i].attribute("id");
    if (!id || *id != "app")
      continue;
    int depth = 0;
    for (size_t k = i; k < own.size(); ++k) {
      if (own[k].name.empty())
        continue;
      depth += (own[k].opens ? 1 : 0) - (own[k].closes ? 1 : 0);
      if (depth == 0)
        return shell.substr(0, own[i].end) + body + shell.substr(own[k].begin);
    }
  }
  throw std::runtime_error("The window has no frame.");
}

} // namespace shard::ui::themes
