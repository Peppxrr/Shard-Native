// Looks at the text of a drawing before the drawing library reads it. The library
// trusts what it is given: it opens the files an <image> names, follows <use>
// elements that repeat themselves until the memory is used up, and goes as deep as
// the elements are nested. A drawing from a theme is only passed on when none of
// that can happen.
#pragma once

#include <cstdint>
#include <string_view>

namespace shard::ui::themes {

// Throws css::Unsupported with the reason when the drawing cannot be used. Returns
// the number of pixels of all pictures in it.
uint64_t scanSvg(std::string_view svg);

} // namespace shard::ui::themes
