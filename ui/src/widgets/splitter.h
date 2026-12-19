// <shard-splitter axis="x"/>: the divider between two panes. axis="x" moves
// left and right, axis="y" up and down.
//
// It only says which keys it uses; the page listens to `drag` and `keydown`,
// because it knows how far the panes may go.
#pragma once

#include "runtime/elements/element.h"
#include "runtime/shortcuts.h"

namespace shard::ui {

class SplitterElement final : public BoxElement, public KeyConsumer {
public:
  explicit SplitterElement(const Rml::String& tag);
  bool wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const override;
};

} // namespace shard::ui
