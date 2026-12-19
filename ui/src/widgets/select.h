// <shard-select data-value="monitor" aria-label="Display">
//   <option value="1">Dell S2721DGF</option>
//   <option data-for="m : monitors" ...>   (wrap bound options in a <div data-for>)
// </shard-select>
//
// Shows the text of the chosen option and opens a menu with all of them.
// `placeholder` is shown while the value matches none. An option can have an
// `icon` and be `disabled`.
#pragma once

#include "widgets/control.h"
#include "widgets/menu.h"

namespace shard::ui {

class SelectElement final : public Control {
public:
  explicit SelectElement(const Rml::String& tag);
  bool wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const override;

protected:
  void build() override;
  void sync() override;
  void ProcessDefaultAction(Rml::Event& event) override;

private:
  struct Option {
    std::string value, label, icon;
    bool disabled;
  };
  std::vector<Option> options() const;
  void open();

  Rml::Element* text_ = nullptr;
  LayerId menu_ = 0;
};

} // namespace shard::ui
