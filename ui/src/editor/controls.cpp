#include "editor/controls.h"

#include "editor/timeline_scale.h"

#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/Factory.h>

#include <cstdlib>

namespace shard::ui::editor {

std::optional<std::string> ClockElement::parse(const std::string& text, std::string& problem) const
{
  if (const auto seconds = parseClock(text))
    return numberText(*seconds);
  problem = "Enter a time such as 0:13.210.";
  return std::nullopt;
}

std::string ClockElement::display(const std::string& value) const
{
  return value.empty() ? value : formatClock(std::strtod(value.c_str(), nullptr), true);
}

void registerControls()
{
  static Rml::ElementInstancerGeneric<ClockElement> clock;
  Rml::Factory::RegisterElementInstancer("shard-clock", &clock);
}

} // namespace shard::ui::editor
