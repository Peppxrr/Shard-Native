// What the controls have in common.
//
// A control keeps its state in attributes, so RCSS can show it and a data model
// can fill it:
//
//   <shard-select data-value="monitor">      value follows the variable and back
//   <shard-switch data-checked="play_sound"/>
//
// It reports a change by the user with a `change` event whose `value` parameter
// is the new value. `commit` follows when the user is done: a slider was let
// go, a field was left. From C++:
//
//   on("#volume", "commit", [](Rml::Event& event) { event.GetParameter<float>("value", 0); });
//   setValue(find("#volume"), "0.8");
#pragma once

#include "runtime/elements/element.h"
#include "runtime/shortcuts.h"
#include "widgets/dom.h"

#include <string>

namespace shard::ui {

inline std::string valueOf(const Rml::Element* control) { return control ? control->GetAttribute<Rml::String>("value", "") : std::string(); }
inline void setValue(Rml::Element* control, const std::string& value)
{
  if (control)
    dom::attribute(control, "value", value);
}
inline bool isChecked(const Rml::Element* control) { return control && control->HasAttribute("checked"); }
inline void setChecked(Rml::Element* control, bool checked)
{
  if (control)
    dom::flag(control, "checked", checked);
}

// "12.5" for 12.5, "12" for 12.
std::string numberText(double value, int decimals = 3);

class Control : public BoxElement, public KeyConsumer {
public:
  explicit Control(const Rml::String& tag) : BoxElement(tag) {}
  bool wantsKey(Rml::Input::KeyIdentifier, int) const override { return false; }

protected:
  // Creates the parts below the control, once, after the children from the RML.
  virtual void build() {}
  // Runs every frame before styles are computed: bring the parts in line with
  // the attributes and children. Must be cheap when nothing changed.
  virtual void sync() {}

  void OnUpdate() final
  {
    if (!built_) {
      built_ = true;
      build();
    }
    sync();
  }

  // The user chose `value`: store it, then tell the data model and listeners.
  void change(const std::string& value)
  {
    dom::attribute(this, "value", value);
    Rml::Dictionary parameters;
    parameters["value"] = value;
    DispatchEvent(Rml::EventId::Change, parameters);
  }
  void commit()
  {
    Rml::Dictionary parameters;
    parameters["value"] = GetAttribute<Rml::String>("value", "");
    DispatchEvent("commit", parameters);
  }
  bool enabled() const { return !dom::disabled(this); }

private:
  bool built_ = false;
};

} // namespace shard::ui
