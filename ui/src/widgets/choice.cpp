#include "widgets/choice.h"

#include <algorithm>

namespace shard::ui {

namespace {

void collect(Rml::Element* element, std::vector<Rml::Element*>& out)
{
  for (int i = 0; i < element->GetNumChildren(); ++i) {
    Rml::Element* child = element->GetChild(i);
    if (child->HasAttribute("value"))
      out.push_back(child);
    else
      collect(child, out);
  }
}

} // namespace

ChoiceElement::ChoiceElement(const Rml::String& tag) : Control(tag)
{
  const bool tabs = tag == "shard-tabs", cards = tag == "shard-choices";
  itemClass_ = tabs ? "tab" : cards ? "choice" : "segment";
  selected_ = tabs ? "aria-selected" : cards ? "aria-checked" : "aria-pressed";
  SetAttribute("role", tabs ? "tablist" : "radiogroup");
}

std::vector<Rml::Element*> ChoiceElement::items() const
{
  std::vector<Rml::Element*> out;
  collect(const_cast<ChoiceElement*>(this), out);
  return out;
}

void ChoiceElement::sync()
{
  const std::string value = valueOf(this);
  for (Rml::Element* item : items()) {
    if (!item->IsClassSet(itemClass_))
      item->SetClass(itemClass_, true);
    dom::attribute(item, selected_, item->GetAttribute<Rml::String>("value", "") == value ? "true" : "false");
  }
}

void ChoiceElement::choose(Rml::Element* item)
{
  const auto value = item->GetAttribute<Rml::String>("value", "");
  if (value == valueOf(this) || !enabled() || item->HasAttribute("disabled"))
    return;
  change(value);
  commit();
}

bool ChoiceElement::wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const
{
  using namespace Rml::Input;
  return !modifiers && (key == KI_LEFT || key == KI_RIGHT || key == KI_UP || key == KI_DOWN || key == KI_HOME || key == KI_END) && IsPseudoClassSet("focus-visible");
}

void ChoiceElement::ProcessDefaultAction(Rml::Event& event)
{
  using namespace Rml::Input;
  if (event == Rml::EventId::Click) {
    const std::vector<Rml::Element*> all = items();
    for (Rml::Element* e = event.GetTargetElement(); e && e != this; e = e->GetParentNode())
      if (std::find(all.begin(), all.end(), e) != all.end()) {
        choose(e);
        Focus(false); // not the item, so that the arrow keys work from here
        SetPseudoClass("focus-visible", false);
        break;
      }
  } else if (event == Rml::EventId::Keydown && event.GetTargetElement() == this) {
    const KeyChord chord = chordOf(event);
    const std::vector<Rml::Element*> all = items();
    const int count = static_cast<int>(all.size());
    int at = -1;
    for (int i = 0; i < count; ++i)
      if (all[static_cast<size_t>(i)]->GetAttribute<Rml::String>("value", "") == valueOf(this))
        at = i;
    int to = at;
    switch (chord.modifiers ? KI_UNKNOWN : chord.key) {
    case KI_LEFT:
    case KI_UP: to = std::max(0, at - 1); break;
    case KI_RIGHT:
    case KI_DOWN: to = std::min(count - 1, at + 1); break;
    case KI_HOME: to = 0; break;
    case KI_END: to = count - 1; break;
    default: break;
    }
    if (to != at && to >= 0 && to < count) {
      choose(all[static_cast<size_t>(to)]);
      event.StopPropagation();
      return;
    }
  }
  Control::ProcessDefaultAction(event);
}

} // namespace shard::ui
