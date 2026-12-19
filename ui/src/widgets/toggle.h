// <shard-switch data-checked="play_sound" aria-label="Play a sound"/>
// On while it has the `checked` attribute. `change` carries true or false.
#pragma once

#include "widgets/control.h"

namespace shard::ui {

class SwitchElement final : public Control {
public:
  explicit SwitchElement(const Rml::String& tag) : Control(tag) { SetAttribute("role", "switch"); }

protected:
  void build() override;
  void sync() override;
  void ProcessDefaultAction(Rml::Event& event) override;

private:
  Rml::Element* toggle_ = nullptr;
};

} // namespace shard::ui
