// Menus: what a button, a select or the right mouse button opens.
//
//   on("#more", "click", [this](Rml::Event& event) {
//     openMenu({.anchor = event.GetCurrentElement()}, {
//       {.label = "Rename", .icon = "pencil", .shortcut = "F2", .action = [this] { rename(); }},
//       MenuItem::line(),
//       {.label = "Delete", .icon = "trash-2", .danger = true, .action = [this] { remove(); }},
//     });
//   });
//   on(card, "contextmenu", [](Rml::Event& event) { openContextMenu(event, items); });
#pragma once

#include "widgets/overlays.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui {

struct MenuItem {
  std::string label;
  std::string icon;
  std::string shortcut; // only shown
  std::optional<bool> checked; // shows a check mark when true
  bool disabled = false;
  bool danger = false;
  std::function<void()> action; // after the menu is gone
  bool separator = false;

  static MenuItem line()
  {
    MenuItem item;
    item.separator = true;
    return item;
  }
};

struct MenuOptions {
  Rml::Element* anchor = nullptr;
  std::optional<Rml::Vector2f> point; // window pixels
  Align align = Align::Start;
  bool matchWidth = false;
  std::string component = "context-menu";
  std::string label; // aria-label
  std::function<void()> closed;
};

// Type to find, arrow keys, Enter. Opens again for the same anchor: closes.
LayerId openMenu(MenuOptions options, std::vector<MenuItem> items);
// At the mouse, or next to the focused element for the menu key.
LayerId openContextMenu(const Rml::Event& contextmenu, std::vector<MenuItem> items);

// Feeds a key to an open menu, as if it had been pressed now.
void typeIntoMenu(LayerId id, Rml::Input::KeyIdentifier key);

} // namespace shard::ui
