#include "widgets/slider.h"

#include <algorithm>
#include <cmath>

namespace shard::ui {

SliderElement::SliderElement(const Rml::String& tag) : Control(tag)
{
  SetAttribute("role", "slider");
  for (const auto id : {Rml::EventId::Dragend, Rml::EventId::Mouseup})
    AddEventListener(id, this);
}

SliderElement::~SliderElement()
{
  for (const auto id : {Rml::EventId::Dragend, Rml::EventId::Mouseup})
    RemoveEventListener(id, this);
}

void SliderElement::build()
{
  track_ = dom::add(this, "div", "slider__track");
  fill_ = dom::add(track_, "div", "slider__fill");
  thumb_ = dom::add(track_, "div", "slider__thumb");
}

double SliderElement::current() const { return std::clamp(GetAttribute<double>("value", minimum()), minimum(), std::max(minimum(), maximum())); }

double SliderElement::step() const
{
  const double step = GetAttribute<double>("step", 1);
  return step > 0 ? step : 1;
}

void SliderElement::sync()
{
  const double range = maximum() - minimum();
  const double part = range > 0 ? (current() - minimum()) / range * 100 : 0;
  if (part == drawn_)
    return;
  drawn_ = part;
  const Rml::Property percent(static_cast<float>(part), Rml::Unit::PERCENT);
  fill_->SetProperty(Rml::PropertyId::Width, percent);
  thumb_->SetProperty(Rml::PropertyId::Left, percent);
}

void SliderElement::move(double value)
{
  const double steps = std::round((value - minimum()) / step());
  const double next = std::clamp(minimum() + steps * step(), minimum(), std::max(minimum(), maximum()));
  if (std::abs(next - current()) > step() * 1e-6)
    change(numberText(next, 6));
}

void SliderElement::moveTo(float x)
{
  const dom::Rect rect = dom::rectOf(track_);
  if (rect.width > 0)
    move(minimum() + static_cast<double>((x - rect.x) / rect.width) * (maximum() - minimum()));
}

bool SliderElement::wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const
{
  using namespace Rml::Input;
  return !modifiers && (key == KI_LEFT || key == KI_RIGHT || key == KI_UP || key == KI_DOWN || key == KI_HOME || key == KI_END || key == KI_PRIOR || key == KI_NEXT);
}

void SliderElement::ProcessDefaultAction(Rml::Event& event)
{
  using namespace Rml::Input;
  if (event == Rml::EventId::Mousedown && event.GetParameter<int>("button", 0) == 0 && enabled()) {
    pressed_ = true;
    moveTo(event.GetParameter("mouse_x", 0.f));
  } else if (event == Rml::EventId::Drag && pressed_) {
    moveTo(event.GetParameter("mouse_x", 0.f));
  } else if (event == Rml::EventId::Keydown && enabled()) {
    const KeyChord chord = chordOf(event);
    if (wantsKey(chord.key, chord.modifiers)) {
      const double before = current();
      switch (chord.key) {
      case KI_LEFT:
      case KI_DOWN: move(before - step()); break;
      case KI_RIGHT:
      case KI_UP: move(before + step()); break;
      case KI_PRIOR: move(before + 10 * step()); break;
      case KI_NEXT: move(before - 10 * step()); break;
      case KI_HOME: move(minimum()); break;
      case KI_END: move(maximum()); break;
      default: break;
      }
      if (current() != before)
        commit();
      event.StopPropagation();
      return;
    }
  }
  Control::ProcessDefaultAction(event);
}

// The end of a press has no default action to hook into.
void SliderElement::ProcessEvent(Rml::Event& event)
{
  if (pressed_ && (event == Rml::EventId::Dragend || (event == Rml::EventId::Mouseup && event.GetParameter<int>("button", 0) == 0))) {
    pressed_ = false;
    commit();
  }
}

} // namespace shard::ui
