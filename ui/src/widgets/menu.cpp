#include "widgets/menu.h"

#include <algorithm>
#include <cctype>

namespace shard::ui {

namespace {

// Ten rows of a select and half of the next, which shows that there are more.
constexpr float kSelectHeight = 340;

struct Menu {
  std::vector<MenuItem> items;
  std::vector<Rml::Element*> rows; // same order; separators included
  int active = -1;
  std::string typed;
  double typedAt = 0;
  LayerId id = 0;
  std::shared_ptr<Listeners> listeners = std::make_shared<Listeners>();

  bool selectable(int i) const { return i >= 0 && i < static_cast<int>(items.size()) && !items[static_cast<size_t>(i)].separator && !items[static_cast<size_t>(i)].disabled; }

  void activate(int index, bool scroll)
  {
    if (index == active)
      return;
    if (active >= 0)
      dom::flag(rows[static_cast<size_t>(active)], "data-active", false);
    active = index;
    if (active < 0)
      return;
    dom::flag(rows[static_cast<size_t>(active)], "data-active", true);
    if (scroll)
      rows[static_cast<size_t>(active)]->ScrollIntoView(Rml::ScrollAlignment::Nearest);
  }

  // The next selectable row from `from` in steps of `direction`.
  void step(int from, int direction, bool wrap)
  {
    const int count = static_cast<int>(items.size());
    for (int i = from, seen = 0; seen < count; ++seen, i += direction) {
      if (wrap)
        i = (i + count) % count;
      if (i < 0 || i >= count)
        return;
      if (selectable(i)) {
        activate(i, true);
        return;
      }
    }
  }

  void choose(int index)
  {
    if (!selectable(index))
      return;
    const auto action = items[static_cast<size_t>(index)].action;
    Overlays::get().close(id); // may destroy this
    if (action)
      action();
  }

  void find(char letter)
  {
    const double now = runtime::now();
    if (now - typedAt > 1)
      typed.clear();
    typedAt = now;
    typed += letter;
    // The same letter again and again walks through everything that starts with it.
    const bool repeated = typed.find_first_not_of(letter) == std::string::npos;
    const std::string wanted = repeated ? std::string(1, letter) : typed;
    const int count = static_cast<int>(items.size());
    for (int i = 0; i < count; ++i) {
      const int index = (std::max(active, 0) + i + (repeated && active >= 0 ? 1 : 0)) % count;
      const std::string& label = items[static_cast<size_t>(index)].label;
      if (selectable(index) && label.size() >= wanted.size() &&
          std::equal(wanted.begin(), wanted.end(), label.begin(), [](char a, char b) { return a == static_cast<char>(std::toupper(static_cast<unsigned char>(b))); })) {
        activate(index, true);
        return;
      }
    }
  }

  // A menu keeps every key to itself.
  void key(Rml::Input::KeyIdentifier key, int modifiers)
  {
    using namespace Rml::Input;
    const int count = static_cast<int>(items.size());
    switch (key) {
    case KI_DOWN: step(active + 1, 1, true); break;
    case KI_UP: step(active < 0 ? count - 1 : active - 1, -1, true); break;
    case KI_HOME: step(0, 1, false); break;
    case KI_END: step(count - 1, -1, false); break;
    case KI_NEXT: step(std::min(count - 1, std::max(active, 0) + 8), -1, false); break;
    case KI_PRIOR: step(std::max(0, active - 8), 1, false); break;
    case KI_ESCAPE:
    case KI_TAB: Overlays::get().close(id); break;
    case KI_RETURN:
    case KI_NUMPADENTER: choose(active); break;
    case KI_SPACE:
      if (!typed.empty() && runtime::now() - typedAt <= 1)
        find(' ');
      else
        choose(active);
      break;
    default:
      if (modifiers & (KM_CTRL | KM_ALT | KM_META))
        break;
      if (key >= KI_A && key <= KI_Z)
        find(static_cast<char>('A' + (key - KI_A)));
      else if (key >= KI_0 && key <= KI_9)
        find(static_cast<char>('0' + (key - KI_0)));
    }
  }

  int rowAt(Rml::Element* element) const
  {
    for (; element; element = element->GetParentNode())
      if (const auto it = std::find(rows.begin(), rows.end(), element); it != rows.end())
        return static_cast<int>(it - rows.begin());
    return -1;
  }
};

} // namespace

LayerId openMenu(MenuOptions options, std::vector<MenuItem> items)
{
  Overlays& overlays = Overlays::get();
  const bool select = options.component == "select-menu";
  PopoverOptions popover;
  popover.anchor = options.anchor;
  popover.point = options.point;
  popover.align = options.align;
  popover.matchWidth = options.matchWidth;
  popover.component = options.component;
  popover.classes = "menu";
  if (select)
    popover.maxHeight = kSelectHeight;
  popover.closed = std::move(options.closed);
  const LayerId id = overlays.openPopover(std::move(popover), nullptr);
  if (!id)
    return 0;
  Overlays::Layer& layer = *overlays.top();

  auto menu = std::make_shared<Menu>();
  menu->id = id;
  menu->items = std::move(items);
  layer.panel->SetAttribute("role", select ? "listbox" : "menu");
  if (!options.label.empty())
    layer.panel->SetAttribute("aria-label", options.label);
  for (const MenuItem& item : menu->items) {
    Rml::Element* row = dom::add(layer.panel, "div", item.separator ? "menu__line" : "menu__item");
    menu->rows.push_back(row);
    if (item.separator)
      continue;
    row->SetAttribute("role", select ? "option" : "menuitem");
    dom::flag(row, "disabled", item.disabled);
    dom::flag(row, "data-danger", item.danger);
    if (item.checked)
      row->SetAttribute(select ? "aria-selected" : "aria-checked", *item.checked ? "true" : "false");
    if (!item.icon.empty())
      dom::add(row, "shard-icon")->SetAttribute("name", item.icon);
    dom::setText(dom::add(row, "span", "menu__label"), item.label);
    if (!item.shortcut.empty())
      dom::setText(dom::add(row, "span", "menu__shortcut"), item.shortcut);
    if (item.checked)
      dom::add(row, "shard-icon", "menu__check")->SetAttribute("name", "check");
  }
  // Start at the checked row; otherwise only the keyboard needs one.
  const auto checked = std::find_if(menu->items.begin(), menu->items.end(), [](const MenuItem& i) { return i.checked.value_or(false); });
  if (checked != menu->items.end())
    menu->active = static_cast<int>(checked - menu->items.begin());
  else if (overlays.keyboardInUse())
    menu->step(0, 1, false);
  if (menu->active >= 0) {
    dom::flag(menu->rows[static_cast<size_t>(menu->active)], "data-active", true);
    layer.placed = [row = ElementRef(menu->rows[static_cast<size_t>(menu->active)])] {
      if (row)
        row->ScrollIntoView(Rml::ScrollAlignment::Nearest);
    };
  }

  menu->listeners->add(layer.panel, "mousemove", [menu = menu.get()](Rml::Event& event) {
    const int row = menu->rowAt(event.GetTargetElement());
    menu->activate(menu->selectable(row) ? row : -1, false);
  });
  menu->listeners->add(layer.panel, "mouseup", [menu = menu.get()](Rml::Event& event) {
    if (event.GetParameter<int>("button", 0) == 0)
      menu->choose(menu->rowAt(event.GetTargetElement()));
  });
  layer.key = [menu](const Rml::Event& event) {
    const KeyChord chord = chordOf(event);
    const auto keep = menu; // choosing closes the layer that owns this
    keep->key(chord.key, chord.modifiers);
    return true;
  };
  return id;
}

LayerId openContextMenu(const Rml::Event& event, std::vector<MenuItem> items)
{
  MenuOptions options;
  options.anchor = event.GetTargetElement();
  options.point = Rml::Vector2f(event.GetParameter("mouse_x", 0.f), event.GetParameter("mouse_y", 0.f));
  return openMenu(std::move(options), std::move(items));
}

void typeIntoMenu(LayerId id, Rml::Input::KeyIdentifier key)
{
  Overlays::Layer* layer = Overlays::get().top();
  if (!layer || layer->id != id || !layer->key)
    return;
  Rml::Dictionary parameters;
  parameters["key_identifier"] = static_cast<int>(key);
  layer->root->DispatchEvent(Rml::EventId::Keydown, parameters);
}

} // namespace shard::ui
