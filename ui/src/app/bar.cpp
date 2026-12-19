#include "app/bar.h"

#include "runtime/elements/element.h"

#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/Factory.h>

namespace shard::ui::app {

namespace {

constexpr float kWindowButtons = 138; // --window-controls-w

// What the children need side by side, however wide the element is now.
float naturalWidth(Rml::Element* row)
{
  float width = 0;
  for (int i = 0; i < row->GetNumChildren(); ++i)
    width += row->GetChild(i)->GetBox().GetSize(Rml::BoxArea::Margin).x;
  return width;
}

class BarElement final : public BoxElement {
public:
  explicit BarElement(const Rml::String& tag) : BoxElement(tag)
  {
    SetAttribute("data-size-container", "");
    SetAttribute("data-shard-slot", "titlebar");
    SetAttribute("data-app-region", "drag");
  }

  bool settle(float scale) override
  {
    float title = 0, tabs = 0, tools = 0;
    for (int i = 0; i < GetNumChildren(); ++i) {
      Rml::Element* child = GetChild(i);
      if (child->IsClassSet("bar-title"))
        title = child->GetBox().GetSize(Rml::BoxArea::Margin).x;
      else if (child->IsClassSet("bar-tabs"))
        tabs = naturalWidth(child) + 16 * scale;
      else if (child->IsClassSet("bar-tools"))
        tools = child->GetAttribute<float>("data-min", 0) * scale;
    }
    const float room = GetBox().GetSize(Rml::BoxArea::Content).x;
    const float first = GetBox().GetSize(Rml::BoxArea::Border).x - kWindowButtons * scale -
                        GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Left);
    const char* rows = title + tabs + tools <= first ? "1" : title + tabs <= first || room <= 0 ? "2" : "3";
    const bool changed = BoxElement::settle(scale);
    if (GetAttribute<Rml::String>("data-rows", "") == rows)
      return changed;
    SetAttribute("data-rows", rows);
    return true;
  }

protected:
  void OnLayout() override
  {
    BoxElement::OnLayout();
    OnResize(); // the children may have changed
  }
};

} // namespace

void registerBar()
{
  static Rml::ElementInstancerGeneric<BarElement> instancer;
  Rml::Factory::RegisterElementInstancer("shard-bar", &instancer);
}

} // namespace shard::ui::app
