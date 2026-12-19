// The one place that says what "narrow" means. The window's <body> and every
// element with a data-size-container attribute carry data-width, set from their
// own width, so a page adapts to the room it has, not to the monitor:
//
//   [data-width="narrow"] .filters { display: none; }
#pragma once

namespace shard::ui {

struct SizeClass {
  const char* name;
  float below; // dp
};

inline constexpr SizeClass kWidthClasses[] = {{"narrow", 720}, {"medium", 1200}, {"wide", 2000}, {"ultrawide", 1e9f}};
// data-height, on <body> only.
inline constexpr SizeClass kHeightClasses[] = {{"short", 560}, {"normal", 1e9f}};

template <int N> constexpr const char* sizeClass(const SizeClass (&classes)[N], float dp)
{
  for (const SizeClass& c : classes)
    if (dp < c.below)
      return c.name;
  return classes[N - 1].name;
}

} // namespace shard::ui
