// Controls that only the editor has.
//
//   <shard-clock value="13.21"/>     a time such as 0:13.210, stored in seconds
#pragma once

#include "widgets/field.h"

namespace shard::ui::editor {

// `commit` carries the seconds once the field is left or Enter is pressed.
class ClockElement final : public FieldElement {
public:
  explicit ClockElement(const Rml::String& tag) : FieldElement(tag) {}

protected:
  std::optional<std::string> parse(const std::string& text, std::string& problem) const override;
  std::string display(const std::string& value) const override;
};

void registerControls();

} // namespace shard::ui::editor
