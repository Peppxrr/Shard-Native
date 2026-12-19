#include "widgets/select.h"

namespace shard::ui {

namespace {

template <class F> void eachOption(Rml::Element* element, F&& visit)
{
  for (int i = 0; i < element->GetNumChildren(); ++i) {
    Rml::Element* child = element->GetChild(i);
    if (child->GetTagName() == "option")
      visit(child);
    else if (!child->HasAttribute("data-inner"))
      eachOption(child, visit);
  }
}

} // namespace

SelectElement::SelectElement(const Rml::String& tag) : Control(tag)
{
  SetAttribute("data-shard-component", "select");
  SetAttribute("aria-haspopup", "listbox");
  SetAttribute("aria-expanded", "false");
}

void SelectElement::build()
{
  text_ = dom::add(this, "span", "shard-select__value");
  text_->SetAttribute("data-inner", "");
  Rml::Element* chevron = dom::add(this, "shard-icon", "shard-select__chev");
  chevron->SetAttribute("data-inner", "");
  chevron->SetAttribute("name", "chevron-down");
}

std::vector<SelectElement::Option> SelectElement::options() const
{
  std::vector<Option> out;
  eachOption(const_cast<SelectElement*>(this), [&](Rml::Element* option) {
    // Elements of data-for that are only templates have no text of their own.
    if (option->IsVisible() || !option->HasAttribute("data-for"))
      out.push_back({option->GetAttribute<Rml::String>("value", ""), dom::trimmed(dom::textOf(option)), option->GetAttribute<Rml::String>("icon", ""),
                     option->HasAttribute("disabled")});
  });
  return out;
}

void SelectElement::sync()
{
  const std::string value = valueOf(this);
  std::string label;
  bool found = false;
  eachOption(this, [&](Rml::Element* option) {
    if (!found && option->GetAttribute<Rml::String>("value", "") == value) {
      found = true;
      label = dom::trimmed(dom::textOf(option));
    }
  });
  if (!found)
    label = GetAttribute<Rml::String>("placeholder", "");
  dom::setText(text_, label);
  dom::flag(this, "data-placeholder", !found);
  dom::attribute(this, "aria-expanded", menu_ && Overlays::get().isOpen(menu_) ? "true" : "false");
}

void SelectElement::open()
{
  std::vector<MenuItem> items;
  for (Option& option : options()) {
    MenuItem item;
    item.label = option.label;
    item.icon = option.icon;
    item.disabled = option.disabled;
    item.checked = option.value == valueOf(this);
    item.action = [self = ElementRef(this), value = option.value] {
      if (auto* select = static_cast<SelectElement*>(self.get()); select && value != valueOf(select)) {
        select->change(value);
        select->commit();
      }
    };
    items.push_back(std::move(item));
  }
  MenuOptions options;
  options.anchor = this;
  options.matchWidth = true;
  options.component = "select-menu";
  options.label = GetAttribute<Rml::String>("aria-label", "");
  menu_ = openMenu(std::move(options), std::move(items));
}

bool SelectElement::wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const
{
  using namespace Rml::Input;
  const bool letter = (key >= KI_A && key <= KI_Z) || (key >= KI_0 && key <= KI_9);
  return !modifiers && (key == KI_UP || key == KI_DOWN || letter) && IsPseudoClassSet("focus-visible");
}

void SelectElement::ProcessDefaultAction(Rml::Event& event)
{
  using namespace Rml::Input;
  if (event == Rml::EventId::Click) {
    open();
  } else if (event == Rml::EventId::Keydown && event.GetTargetElement() == this && enabled()) {
    const KeyChord chord = chordOf(event);
    const bool letter = (chord.key >= KI_A && chord.key <= KI_Z) || (chord.key >= KI_0 && chord.key <= KI_9);
    if ((!chord.modifiers && (chord.key == KI_UP || chord.key == KI_DOWN || chord.key == KI_F4 || letter)) ||
        (chord.modifiers == KM_ALT && chord.key == KI_DOWN)) {
      event.StopPropagation();
      open();
      if (letter)
        typeIntoMenu(menu_, chord.key);
      return;
    }
  }
  Control::ProcessDefaultAction(event);
}

} // namespace shard::ui
