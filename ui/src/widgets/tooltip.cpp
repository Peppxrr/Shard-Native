#include "widgets/tooltip.h"

#include "runtime/shortcuts.h"

namespace shard::ui {

namespace {

constexpr double kDelay = 0.5;
constexpr double kStillWarm = 0.4; // moving along a toolbar shows the next one at once

Rml::Element* titled(Rml::Element* element)
{
  for (; element; element = element->GetParentNode())
    if (!element->GetAttribute<Rml::String>("title", "").empty())
      return element;
  return nullptr;
}

} // namespace

Tooltips::Tooltips(Overlays& overlays) : overlays_(overlays)
{
  hooks_.push_back(overlays.runtime().onFrame([this] {
    frame();
    return false;
  }));
  hooks_.push_back(overlays.runtime().onLayout([this] { return layout(); }));
  Rml::Element* root = overlays.runtime().context().GetRootElement();
  for (const char* event : {"mousedown", "mousescroll", "keydown"})
    listeners_.add(root, event, [this](Rml::Event&) {
      dismissed_ = true;
      hide();
    }, true);
}

void Tooltips::frame()
{
  Rml::Context& context = overlays_.runtime().context();
  Rml::Element* focus = overlays_.focused();
  Rml::Element* element = overlays_.keyboardInUse() ? (focus && focus->IsPseudoClassSet("focus-visible") ? titled(focus) : nullptr)
                                                    : titled(context.GetHoverElement());
  const double now = runtime::now();
  if (element != candidate_.get()) {
    candidate_ = element;
    since_ = now;
    dismissed_ = false;
    const bool warm = shown_ || now - hiddenAt_ < kStillWarm;
    hide();
    if (element) {
      if (warm)
        since_ = now - kDelay;
      else
        runtime::after(kDelay, [] {}); // wakes the loop for the next frame
    }
  }
  if (!element || dismissed_ || now - since_ < kDelay - 0.001)
    return;

  Rml::Element* host = overlays_.host();
  if (!host)
    return;
  if (!box_) {
    Rml::Element* box = dom::add(host, "div", "tooltip");
    box->SetAttribute("data-shard-component", "tooltip");
    box->SetAttribute("role", "tooltip");
    dom::add(box, "span", "tooltip__text");
    dom::add(box, "span", "tooltip__shortcut");
    box_ = box;
  }
  dom::setText(box_->GetChild(0), element->GetAttribute<Rml::String>("title", ""));
  std::string keys;
  for (const std::string& part : chordParts(element->GetAttribute<Rml::String>("data-shortcut", "")))
    keys += (keys.empty() ? "" : "+") + part;
  dom::setText(box_->GetChild(1), keys);
  if (!shown_) {
    shown_ = element;
    box_->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::Block));
    box_->SetProperty(Rml::PropertyId::Visibility, Rml::Property(Rml::Style::Visibility::Hidden));
  }
}

bool Tooltips::layout()
{
  if (!shown_ || !box_)
    return false;
  const float dp = overlays_.runtime().scale();
  const Rml::Vector2i window = overlays_.runtime().context().GetDimensions();
  const Rml::Vector2f size = box_->GetBox().GetSize(Rml::BoxArea::Border);
  const bool beside = shown_->GetAttribute<Rml::String>("data-tooltip-side", "") == "right";
  const Placed placed = place(dom::rectOf(shown_.get()), size.x, size.y, static_cast<float>(window.x), static_cast<float>(window.y),
                              beside ? Side::Right : Side::Below, Align::Center, 6 * dp, 8 * dp);
  bool changed = dom::setPixels(box_.get(), Rml::PropertyId::Left, placed.x);
  changed = dom::setPixels(box_.get(), Rml::PropertyId::Top, placed.y) || changed;
  if (box_->GetLocalProperty(Rml::PropertyId::Visibility)) {
    box_->RemoveProperty(Rml::PropertyId::Visibility);
    changed = true;
  }
  return changed;
}

void Tooltips::hide()
{
  if (!shown_)
    return;
  shown_.reset();
  hiddenAt_ = runtime::now();
  if (box_)
    box_->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::None));
}

} // namespace shard::ui
