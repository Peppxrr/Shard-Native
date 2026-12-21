#include "runtime/elements/element.h"

#include "runtime/elements/icon.h"
#include "runtime/elements/image.h"
#include "runtime/size_classes.h"

#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/Factory.h>

#include <algorithm>

namespace shard::ui {

namespace {
std::vector<BoxElement*> g_resized;
} // namespace

BoxElement::~BoxElement()
{
  if (container_)
    std::erase(g_resized, this);
}

std::vector<BoxElement*> BoxElement::takeResized(const Rml::Context* context)
{
  std::vector<BoxElement*> taken;
  std::erase_if(g_resized, [&](BoxElement* box) {
    const Rml::Context* own = box->GetContext();
    if (own && own != context)
      return false;
    taken.push_back(box);
    return true;
  });
  return taken;
}

bool BoxElement::settle(float scale)
{
  const char* value = sizeClass(kWidthClasses, GetBox().GetSize(Rml::BoxArea::Border).x / scale);
  if (GetAttribute<Rml::String>("data-width", "") == value)
    return false;
  SetAttribute("data-width", value);
  return true;
}

void BoxElement::OnResize()
{
  if (container_ && std::find(g_resized.begin(), g_resized.end(), this) == g_resized.end())
    g_resized.push_back(this);
}

void BoxElement::OnAttributeChange(const Rml::ElementAttributes& changed)
{
  Element::OnAttributeChange(changed);
  if (changed.find("data-size-container") != changed.end()) {
    container_ = HasAttribute("data-size-container");
    OnResize();
    if (!container_)
      std::erase(g_resized, this);
  }
}

void registerElements()
{
  static Rml::ElementInstancerGeneric<BoxElement> box;
  static Rml::ElementInstancerGeneric<IconElement> icon;
  Rml::Factory::RegisterElementInstancer("*", &box);
  static Rml::ElementInstancerGeneric<ImageElement> image;
  Rml::Factory::RegisterElementInstancer("shard-icon", &icon);
  Rml::Factory::RegisterElementInstancer("shard-image", &image);
}

} // namespace shard::ui
