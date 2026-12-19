#include "widgets/bits.h"

#include <algorithm>

namespace shard::ui {

void MeterElement::OnUpdate()
{
  BoxElement::OnUpdate();
  if (!bar_)
    bar_ = dom::add(this, "div");
  const float value = std::clamp(GetAttribute<float>("value", 0), 0.f, 100.f);
  if (value == drawn_)
    return;
  drawn_ = value;
  bar_->SetProperty(Rml::PropertyId::Width, Rml::Property(value, Rml::Unit::PERCENT));
  if (!HasAttribute("plain"))
    dom::attribute(this, "data-level", value >= 90 ? "danger" : value >= 75 ? "warn" : "normal");
}

void KeysElement::OnAttributeChange(const Rml::ElementAttributes& changed)
{
  BoxElement::OnAttributeChange(changed);
  if (changed.find("keys") == changed.end())
    return;
  while (GetNumChildren() > 0)
    RemoveChild(GetFirstChild());
  for (const std::string& part : chordParts(GetAttribute<Rml::String>("keys", "")))
    dom::setText(dom::add(this, "span", "key"), part);
}

} // namespace shard::ui
