// One of a few, all visible:
//
//   <shard-segmented data-value="seconds">
//     <button value="30">30s</button> <button value="60">1m</button>
//   </shard-segmented>
//   <shard-tabs data-value="tab"><button value="all">All <span>214</span></button>...</shard-tabs>
//   <shard-choices data-value="source">
//     <button value="auto"><h3>Auto</h3><p>Follows games, then returns to the desktop.</p></button>
//   </shard-choices>
//
// The buttons may sit in wrappers, for data-for. The group is one stop for Tab;
// arrow keys move the choice.
#pragma once

#include "widgets/control.h"

#include <vector>

namespace shard::ui {

class ChoiceElement final : public Control {
public:
  explicit ChoiceElement(const Rml::String& tag);
  bool wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const override;

protected:
  void sync() override;
  void ProcessDefaultAction(Rml::Event& event) override;

private:
  std::vector<Rml::Element*> items() const;
  void choose(Rml::Element* item);

  const char* itemClass_;
  const char* selected_; // the attribute that marks the chosen one
};

} // namespace shard::ui
