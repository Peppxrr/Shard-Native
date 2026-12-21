// The element behind every ordinary tag. Adds data-size-container, see
// runtime/size_classes.h.
#pragma once

#include <RmlUi/Core/Element.h>

#include <string>
#include <vector>

namespace shard::ui {

class BoxElement : public Rml::Element {
public:
  using Rml::Element::Element;
  ~BoxElement() override;

  // Runs after a layout that changed the size, before the frame is drawn.
  // Updates the attributes the style sheets look at and returns true when the
  // layout has to run again.
  virtual bool settle(float scale);

  // Containers of a window whose size changed since the last call. Another
  // window may have another scale.
  static std::vector<BoxElement*> takeResized(const Rml::Context* context);

protected:
  void OnResize() override;
  // The size in dp changes with the scale, also where the size in pixels stays.
  void OnDpRatioChange() override { OnResize(); }
  void OnAttributeChange(const Rml::ElementAttributes& changed) override;

private:
  bool container_ = false;
};

// Registers the app's element types with RmlUi.
void registerElements();

} // namespace shard::ui
