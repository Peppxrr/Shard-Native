// layout.rml: a theme's own arrangement of the window. It places the parts of
// the app's window document and adds boxes, text and pictures around them, and
// nothing else. docs/THEME-API.md, "Layout".
#pragma once

#include <functional>
#include <string>

namespace shard::ui::themes {

// The window document with the theme's arrangement. `shell` is the app's
// document, `layout` the theme's file, `picture` gives the path for an <img>
// address or throws. Throws std::runtime_error with a text for the author.
std::string composeShell(const std::string& shell, const std::string& layout, const std::function<std::string(const std::string& address)>& picture);

} // namespace shard::ui::themes
