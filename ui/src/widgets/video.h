// <shard-video>: shows a VideoSurface fitted into the element, with the
// element's background around it. The renderer samples the decoder's picture
// directly (the "shard-video" shader); nothing is copied here.
#pragma once

#include "render/video_surface.h"

#include <RmlUi/Core/CompiledFilterShader.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Geometry.h>

namespace shard::ui {

class VideoElement final : public Rml::Element {
public:
  explicit VideoElement(const Rml::String& tag);

  // Null shows nothing. The surface must outlive the element or be unset.
  void setSurface(const VideoSurface* surface);

protected:
  void OnRender() override;
  void OnResize() override;

private:
  const VideoSurface* surface_ = nullptr;
  Rml::CompiledShader shader_;
  Rml::Geometry geometry_;
  Rml::Vector2f size_, picture_; // what the geometry was made for
};

} // namespace shard::ui
