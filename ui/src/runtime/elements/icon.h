// <shard-icon name="play"/>: assets/icons/play.svg in the text colour. Size it
// with width and height, or let it be as tall as the text (1em).
#pragma once

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Geometry.h>
#include <RmlUi/Core/Texture.h>

#include <memory>
#include <set>
#include <string>

namespace shard::ui {

class IconElement final : public Rml::Element {
public:
  explicit IconElement(const Rml::String& tag) : Rml::Element(tag) {}

  // Icon files may have changed (theme, hot reload).
  static void forgetAll();
  // These are drawn as they are and do not take the text colour.
  static void setColored(std::set<std::string> names);

protected:
  bool GetIntrinsicDimensions(Rml::Vector2f& dimensions, float& ratio) override;
  void OnRender() override;
  void OnResize() override { stale_ = true; }
  void OnAttributeChange(const Rml::ElementAttributes& changed) override;
  void OnPropertyChange(const Rml::PropertyIdSet& changed) override;

private:
  struct Picture;
  std::shared_ptr<Picture> picture_;
  Rml::Geometry geometry_;
  unsigned generation_ = 0;
  bool stale_ = true;
};

} // namespace shard::ui
