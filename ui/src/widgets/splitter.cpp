#include "widgets/splitter.h"

namespace shard::ui {

SplitterElement::SplitterElement(const Rml::String& tag) : BoxElement(tag) { SetAttribute("role", "separator"); }

bool SplitterElement::wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const
{
  using namespace Rml::Input;
  if (modifiers)
    return false;
  return GetAttribute<Rml::String>("axis", "x") == "x" ? key == KI_LEFT || key == KI_RIGHT : key == KI_UP || key == KI_DOWN;
}

} // namespace shard::ui
