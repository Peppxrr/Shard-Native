#include "runtime/elements/icon.h"

#include <RmlUi/Core/CallbackTexture.h>
#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/Log.h>
#include <RmlUi/Core/MeshUtilities.h>
#include <RmlUi/Core/PropertyIdSet.h>
#include <RmlUi/Core/RenderManager.h>

#include <lunasvg/lunasvg.h>

#include <map>
#include <vector>

namespace shard::ui {

struct IconElement::Picture {
  Rml::CallbackTexture texture;
};

namespace {

unsigned g_generation = 0;
std::set<std::string> g_colored;

// White on transparent: the vertex colour turns it into any other.
bool rasterise(const std::string& path, Rml::Vector2i size, std::vector<Rml::byte>& out)
{
  Rml::String svg;
  if (!Rml::GetFileInterface()->LoadFile(path, svg))
    return false;
  for (const std::string_view word : {"currentColor", "currentcolor"})
    for (size_t at = svg.find(word); at != Rml::String::npos; at = svg.find(word, at))
      svg.replace(at, word.size(), "#fff");
  const auto document = lunasvg::Document::loadFromData(svg);
  if (!document)
    return false;
  const lunasvg::Bitmap bitmap = document->renderToBitmap(size.x, size.y);
  if (bitmap.isNull() || bitmap.width() != size.x || bitmap.height() != size.y)
    return false;
  // Premultiplied BGRA to RGBA.
  out.resize(static_cast<size_t>(size.x) * static_cast<size_t>(size.y) * 4);
  for (int y = 0; y < size.y; ++y) {
    const uint8_t* in = bitmap.data() + static_cast<ptrdiff_t>(bitmap.stride()) * y;
    Rml::byte* to = out.data() + static_cast<size_t>(y) * static_cast<size_t>(size.x) * 4;
    for (int x = 0; x < size.x; ++x, in += 4, to += 4) {
      to[0] = in[2];
      to[1] = in[1];
      to[2] = in[0];
      to[3] = in[3];
    }
  }
  return true;
}

} // namespace

void IconElement::forgetAll()
{
  ++g_generation;
}

void IconElement::setColored(std::set<std::string> names)
{
  if (names == g_colored)
    return;
  g_colored = std::move(names);
  forgetAll();
}

bool IconElement::GetIntrinsicDimensions(Rml::Vector2f& dimensions, float& ratio)
{
  const float em = GetComputedValues().font_size();
  dimensions = {em, em};
  ratio = 1.f;
  return true;
}

void IconElement::OnAttributeChange(const Rml::ElementAttributes& changed)
{
  Element::OnAttributeChange(changed);
  if (changed.find("name") != changed.end())
    stale_ = true;
}

void IconElement::OnPropertyChange(const Rml::PropertyIdSet& changed)
{
  Element::OnPropertyChange(changed);
  if (changed.Contains(Rml::PropertyId::Color) || changed.Contains(Rml::PropertyId::Opacity))
    stale_ = true;
  if (changed.Contains(Rml::PropertyId::FontSize))
    DirtyLayout();
}

void IconElement::OnRender()
{
  Rml::RenderManager* manager = GetRenderManager();
  if (!manager)
    return;
  if (stale_ || generation_ != g_generation) {
    stale_ = false;
    generation_ = g_generation;
    picture_.reset();
    geometry_.Release();
    const Rml::String name = GetAttribute<Rml::String>("name", "");
    const Rml::RenderBox box = GetRenderBox(Rml::BoxArea::Content);
    const Rml::Vector2i size = Rml::Vector2i(box.GetFillSize().Round());
    if (name.empty() || size.x <= 0 || size.y <= 0 || size.x > 1024 || size.y > 1024)
      return;

    // The same icon at the same size is one texture, however often it is used.
    struct Key {
      unsigned generation;
      std::string name;
      int width, height;
      auto operator<=>(const Key&) const = default;
    };
    static std::map<Key, std::weak_ptr<Picture>> cache;
    std::erase_if(cache, [](const auto& entry) { return entry.second.expired(); });
    auto& slot = cache[{g_generation, name, size.x, size.y}];
    picture_ = slot.lock();
    if (!picture_) {
      picture_ = std::make_shared<Picture>();
      picture_->texture = manager->MakeCallbackTexture([path = "icons/" + name + ".svg", size](const Rml::CallbackTextureInterface& texture) {
        std::vector<Rml::byte> pixels;
        if (rasterise(path, size, pixels))
          return texture.GenerateTexture(pixels, size);
        Rml::Log::Message(Rml::Log::LT_WARNING, "Cannot draw icon %s", path.c_str());
        return false;
      });
      slot = picture_;
    }
    const auto& computed = GetComputedValues();
    const Rml::Colourb color = g_colored.count(name) ? Rml::Colourb(255, 255, 255, computed.color().alpha) : computed.color();
    Rml::Mesh mesh;
    Rml::MeshUtilities::GenerateQuad(mesh, box.GetFillOffset(), Rml::Vector2f(size), color.ToPremultiplied(computed.opacity()),
                                      {0, 0}, {1, 1});
    geometry_ = manager->MakeGeometry(std::move(mesh));
  }
  if (picture_)
    geometry_.Render(GetAbsoluteOffset(Rml::BoxArea::Border).Round(), picture_->texture);
}

} // namespace shard::ui
