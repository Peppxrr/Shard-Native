#include "widgets/toggle.h"

namespace shard::ui {

void SwitchElement::build()
{
  // The public theme hook is this inner element: the outer one cannot have a
  // data-checked of "true", because there that attribute names a variable.
  toggle_ = dom::add(this, "span", "toggle");
  toggle_->SetAttribute("data-shard-component", "toggle");
  dom::add(dom::add(toggle_, "span", "toggle__track"), "span", "toggle__thumb");
}

void SwitchElement::sync()
{
  const char* state = HasAttribute("checked") ? "true" : "false";
  dom::attribute(toggle_, "data-checked", state);
  dom::attribute(this, "aria-checked", state);
}

void SwitchElement::ProcessDefaultAction(Rml::Event& event)
{
  if (event == Rml::EventId::Click) {
    const bool on = !HasAttribute("checked");
    dom::flag(this, "checked", on);
    Rml::Dictionary parameters;
    parameters["value"] = on;
    parameters["data-binding-override-value"] = on;
    DispatchEvent(Rml::EventId::Change, parameters);
    DispatchEvent("commit", parameters);
  }
  Control::ProcessDefaultAction(event);
}

} // namespace shard::ui
