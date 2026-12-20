// <button variant="primary" icon="save">Save clip</button>
//
// variant: default, primary, ghost, danger or icon (a square with only an icon,
// which needs an aria-label; the label is also its tooltip). `loading` shows a
// spinner, keeps the width and ignores clicks, `disabled` ignores them too.
// Without a variant a <button> has no look of its own, for rows and cards.
//
// Every one of these attributes can be bound: data-attrif-loading="saving",
// data-attr-icon="playing ? 'pause' : 'play'".
#pragma once

#include "widgets/control.h"

#include <optional>
#include <string>

namespace shard::ui {

class ButtonElement final : public BoxElement {
public:
  explicit ButtonElement(const Rml::String& tag) : BoxElement(tag) {}

protected:
  void OnUpdate() override;
  void OnAttributeChange(const Rml::ElementAttributes& changed) override;

private:
  bool stale_ = true;
  std::string look_; // the classes this element added
  std::optional<std::string> copiedTitle_; // the title, while it comes from aria-label
};

} // namespace shard::ui
