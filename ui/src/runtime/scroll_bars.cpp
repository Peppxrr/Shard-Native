#include "runtime/scroll_bars.h"

#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Context.h>

#include <algorithm>

namespace shard::ui {

namespace {

constexpr double kStay = 1;        // seconds after the last movement
constexpr double kOneGesture = 0.4; // between two wheel steps at most
constexpr float kStep = 80;        // dp, the same as in RmlUi

// The bars are children that do not count as such.
template <class Do>
void eachBar(Rml::Element* container, Do apply)
{
  for (int i = container->GetNumChildren(); i < container->GetNumChildren(true); ++i) {
    Rml::Element* child = container->GetChild(i);
    if (child->GetTagName() == "scrollbarvertical" || child->GetTagName() == "scrollbarhorizontal")
      apply(child);
  }
}

bool inUse(Rml::Element* bar)
{
  if (bar->IsPseudoClassSet("hover"))
    return true;
  for (int i = 0; i < bar->GetNumChildren(true); ++i)
    if (bar->GetChild(i)->IsPseudoClassSet("active"))
      return true;
  return false;
}

Rml::Element* scrollable(Rml::Element* element) { return element ? element->GetClosestScrollableContainer() : nullptr; }

bool onlySideways(Rml::Element* container)
{
  const auto overflow = container->GetComputedValues().overflow_y();
  const bool vertical = (overflow == Rml::Style::Overflow::Auto || overflow == Rml::Style::Overflow::Scroll) &&
                        container->GetScrollHeight() > container->GetClientHeight();
  return !vertical && container->GetScrollWidth() > container->GetClientWidth();
}

} // namespace

void ScrollBars::pointerMoved(Rml::Vector2i at)
{
  if (at == pointer_)
    return; // a click, or the page moved under it
  pointer_ = at;
  if (Rml::Element* container = scrollable(context_.GetHoverElement()))
    show(container);
}

void ScrollBars::show(Rml::Element* container)
{
  if (container != shown_.get()) {
    // While its bar is held the pointer may be anywhere.
    bool held = false;
    if (shown_)
      eachBar(shown_.get(), [&](Rml::Element* bar) { held = held || inUse(bar); });
    if (held)
      return;
    if (shown_)
      eachBar(shown_.get(), [](Rml::Element* bar) { bar->SetClass("shown", false); });
    shown_ = container;
  }
  eachBar(container, [](Rml::Element* bar) { bar->SetClass("shown", true); });
  until_ = runtime::now() + kStay;
  if (!timer_)
    timer_ = runtime::after(kStay, [this] { look(); });
}

void ScrollBars::look()
{
  timer_ = 0;
  if (!shown_)
    return;
  const double left = until_ - runtime::now();
  bool used = false;
  eachBar(shown_.get(), [&](Rml::Element* bar) { used = used || inUse(bar); });
  if (left > 0.01 || used) {
    timer_ = runtime::after(left > 0.01 ? left : kStay, [this] { look(); });
    return;
  }
  eachBar(shown_.get(), [](Rml::Element* bar) { bar->SetClass("shown", false); });
  shown_ = nullptr;
}

std::optional<Rml::Vector2f> ScrollBars::wheel(Rml::Vector2f steps)
{
  Rml::Element* container = scrollable(context_.GetHoverElement());
  const double now = runtime::now();
  const bool same = now - wheeledAt_ < kOneGesture;
  wheeledAt_ = now;
  if (!same) {
    wheeled_ = nullptr;
    top_.reset();
  }
  if (!container)
    return steps;

  if (steps.x == 0 && onlySideways(container)) {
    const float at = container->GetScrollLeft(), most = container->GetScrollWidth() - container->GetClientWidth();
    const bool ends = steps.y > 0 ? at >= most - 1 : at <= 1;
    // A page that is being scrolled does not stop because such a row came under
    // the pointer, and at the end of the row it goes on.
    Rml::Element* outer = scrollable(container->GetParentNode());
    if (outer && (wheeled_ ? wheeled_.get() == outer : ends)) {
      show(outer);
      wheeled_ = outer;
      scroll(outer, steps.y);
      return std::nullopt;
    }
    steps = {steps.y, 0};
  }
  show(container);
  wheeled_ = container;
  return steps;
}

void ScrollBars::scroll(Rml::Element* container, float steps)
{
  const float most = std::max(0.f, container->GetScrollHeight() - container->GetClientHeight());
  top_ = std::clamp(top_.value_or(container->GetScrollTop()) + steps * kStep * context_.GetDensityIndependentPixelRatio(), 0.f, most);
  container->ScrollTo({container->GetScrollLeft(), *top_}, Rml::ScrollBehavior::Auto);
}

} // namespace shard::ui
