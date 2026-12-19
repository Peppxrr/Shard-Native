#include "widgets/video.h"

#include <RmlUi/Core/Dictionary.h>
#include <RmlUi/Core/MeshUtilities.h>
#include <RmlUi/Core/RenderManager.h>

#include <algorithm>
#include <cmath>

namespace shard::ui {

VideoElement::VideoElement(const Rml::String& tag) : Rml::Element(tag) {}

void VideoElement::setSurface(const VideoSurface* surface)
{
  if (surface == surface_)
    return;
  surface_ = surface;
  shader_.Release();
  geometry_ = {};
}

void VideoElement::OnResize()
{
  Element::OnResize();
  geometry_ = {};
}

void VideoElement::OnRender()
{
  Element::OnRender();
  Rml::RenderManager* manager = GetRenderManager();
  if (!surface_ || surface_->empty() || !manager)
    return;
  const media::VideoFrame& frame = surface_->frame();
  if (frame.blank || frame.width <= 0 || frame.height <= 0)
    return; // the background is the black of a gap
  if (!shader_) {
    Rml::Dictionary parameters;
    parameters["surface"] = Rml::Variant(static_cast<void*>(const_cast<VideoSurface*>(surface_)));
    shader_ = manager->CompileShader("shard-video", parameters);
    if (!shader_)
      return;
  }

  const Rml::Vector2f box = GetBox().GetSize(Rml::BoxArea::Content);
  const Rml::Vector2f picture(static_cast<float>(frame.width), static_cast<float>(frame.height));
  if (!geometry_ || box != size_ || picture != picture_) {
    size_ = box;
    picture_ = picture;
    // Fitted and on whole pixels, so the picture is not blurred by half a pixel.
    const float scale = std::min(box.x / picture.x, box.y / picture.y);
    const Rml::Vector2f shown(std::round(picture.x * scale), std::round(picture.y * scale));
    const Rml::Vector2f origin(std::round((box.x - shown.x) / 2), std::round((box.y - shown.y) / 2));
    Rml::Mesh mesh;
    Rml::MeshUtilities::GenerateQuad(mesh, origin, shown, Rml::ColourbPremultiplied(255, 255), {0, 0}, {1, 1});
    geometry_ = manager->MakeGeometry(std::move(mesh));
  }
  geometry_.Render(GetAbsoluteOffset(Rml::BoxArea::Content).Round(), {}, shader_);
}

} // namespace shard::ui
