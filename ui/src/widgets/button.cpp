#include "widgets/button.h"

namespace shard::ui {

void ButtonElement::OnAttributeChange(const Rml::ElementAttributes& changed)
{
  BoxElement::OnAttributeChange(changed);
  for (const char* name : {"variant", "icon", "loading", "aria-label"})
    stale_ = stale_ || changed.find(name) != changed.end();
  if (changed.find("class") != changed.end()) {
    look_.clear(); // a class attribute replaces all classes
    stale_ = true;
  }
}

void ButtonElement::OnUpdate()
{
  BoxElement::OnUpdate();
  // The icon keeps its distance from a label, if one is there and shown.
  if (GetNumChildren() > 0 && GetChild(0)->HasAttribute("data-inner")) {
    bool label = false;
    for (int i = 1; i < GetNumChildren(); ++i)
      label = label || (GetChild(i)->IsVisible() && !GetChild(i)->IsClassSet("spinner"));
    if (label != GetChild(0)->IsClassSet("btn__lead"))
      GetChild(0)->SetClass("btn__lead", label);
  }
  if (!stale_)
    return;
  stale_ = false;

  const std::string variant = GetAttribute<Rml::String>("variant", "");
  const std::string look = variant.empty() ? "" : variant == "icon" ? "icon-btn" : "btn--" + variant;
  if (look != look_) {
    if (!look_.empty())
      SetClass(look_, false);
    if (!look.empty())
      SetClass(look, true);
    look_ = look;
  }
  if (!variant.empty()) {
    const bool icon = variant == "icon";
    SetClass("btn", !icon);
    // A page may give the button a more specific name, such as "record-button".
    if (!HasAttribute("data-shard-component"))
      SetAttribute("data-shard-component", icon ? "icon-button" : "button");
    if (!icon)
      dom::attribute(this, "data-variant", variant);
    // The label is the tooltip too, unless the page gives another one. Lists use
    // their rows again for other items, so the copy has to follow the label.
    if (icon && (!HasAttribute("title") || (copiedTitle_ && GetAttribute<Rml::String>("title", "") == *copiedTitle_))) {
      copiedTitle_ = GetAttribute<Rml::String>("aria-label", "");
      dom::attribute(this, "title", *copiedTitle_);
    }
  }

  const std::string icon = GetAttribute<Rml::String>("icon", "");
  Rml::Element* first = GetNumChildren() ? GetChild(0) : nullptr;
  const bool has = first && first->HasAttribute("data-inner");
  if (!icon.empty()) {
    if (!has) {
      Rml::ElementPtr element = dom::create("shard-icon");
      element->SetAttribute("data-inner", "");
      first = first ? InsertBefore(std::move(element), first) : AppendChild(std::move(element));
    }
    dom::attribute(first, "name", icon);
  } else if (has) {
    RemoveChild(first);
  }

  const bool loading = HasAttribute("loading");
  if (!variant.empty() || loading)
    dom::attribute(this, "data-loading", loading ? "true" : "false");
  Rml::Element* last = GetNumChildren() ? GetChild(GetNumChildren() - 1) : nullptr;
  const bool spinning = last && last->IsClassSet("spinner");
  if (loading && !spinning)
    dom::add(this, "shard-icon", "spinner")->SetAttribute("name", "loader");
  else if (!loading && spinning)
    RemoveChild(last);
}

} // namespace shard::ui
