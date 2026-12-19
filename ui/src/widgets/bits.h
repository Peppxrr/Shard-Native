// Two small display elements.
//
//   <shard-meter value="62"/>           a bar, 0 to 100
//   <shard-keys keys="Ctrl+Shift+F8"/>  key caps
//
// A meter turns amber at 75 and red at 90 (data-level), unless it has `plain`:
// progress is not a warning.
#pragma once

#include "widgets/control.h"

namespace shard::ui {

class MeterElement final : public BoxElement {
public:
  explicit MeterElement(const Rml::String& tag) : BoxElement(tag) {}

protected:
  void OnUpdate() override;

private:
  Rml::Element* bar_ = nullptr;
  float drawn_ = -1;
};

class KeysElement final : public BoxElement {
public:
  explicit KeysElement(const Rml::String& tag) : BoxElement(tag) {}

protected:
  void OnAttributeChange(const Rml::ElementAttributes& changed) override;
};

} // namespace shard::ui
