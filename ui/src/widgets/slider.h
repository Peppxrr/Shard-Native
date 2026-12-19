// <shard-slider min="0" max="100" step="5" data-value="volume" aria-label="Volume"/>
// `change` follows the mouse, `commit` comes when it is let go. Arrow keys move
// by one step, Page Up and Down by ten. The filled part takes its colour from
// --slider-fill, so a track can have its own.
#pragma once

#include "widgets/control.h"

#include <RmlUi/Core/EventListener.h>

namespace shard::ui {

class SliderElement final : public Control, public Rml::EventListener {
public:
  explicit SliderElement(const Rml::String& tag);
  ~SliderElement() override;
  bool wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const override;

protected:
  void build() override;
  void sync() override;
  void ProcessDefaultAction(Rml::Event& event) override;
  void ProcessEvent(Rml::Event& event) override;

private:
  double minimum() const { return GetAttribute<double>("min", 0); }
  double maximum() const { return GetAttribute<double>("max", 100); }
  double current() const;
  double step() const;
  void move(double value);
  void moveTo(float x);

  Rml::Element *track_ = nullptr, *fill_ = nullptr, *thumb_ = nullptr;
  double drawn_ = -1;
  bool pressed_ = false;
};

} // namespace shard::ui
