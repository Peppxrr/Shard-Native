#include "runtime/elements/image.h"

#include "runtime/element_ref.h"
#include "runtime/tasks.h"

#include <RmlUi/Core/CallbackTexture.h>
#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementUtilities.h>
#include <RmlUi/Core/Log.h>
#include <RmlUi/Core/MeshUtilities.h>
#include <RmlUi/Core/PropertyIdSet.h>
#include <RmlUi/Core/RenderManager.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <vector>

namespace shard::ui {

namespace {

constexpr size_t kKeepBytes = 48u << 20;      // pictures nothing shows, for scrolling back
constexpr uintmax_t kMaxFile = 64u << 20;

// Sizes are rounded up so that dragging the window edge does not decode every
// picture again at every step.
int roundUp(int pixels)
{
  const int step = pixels <= 256 ? 32 : pixels <= 768 ? 64 : 128;
  return (pixels + step - 1) / step * step;
}

bool readFile(const std::string& name, std::string& out)
{
  std::error_code ec;
  const std::filesystem::path path = std::filesystem::u8path(name);
  if (!std::filesystem::is_regular_file(path, ec))
    return false;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size == 0 || size > kMaxFile)
    return false;
  std::ifstream in(path, std::ios::binary);
  out.resize(static_cast<size_t>(size));
  return in && in.read(out.data(), static_cast<std::streamsize>(out.size()));
}

} // namespace

struct ImageElement::Picture {
  enum class State { Loading, Ready, Failed };
  State state = State::Loading;
  Rml::Vector2i box, size;
  Rml::CallbackTexture texture;
  std::shared_ptr<PixelImage> pixels; // until they are on the GPU
  bool lost = false;                  // the GPU lost them, decode again
  bool native = false;                // not scaled down, so no larger version exists
  uint64_t lastUse = 0;
  runtime::Job job; // ends with the picture: nobody waits for it any more

  size_t bytes() const { return static_cast<size_t>(size.x) * static_cast<size_t>(size.y) * 4; }
  bool good() const { return state == State::Ready && !lost; }
  // Sharp enough at `want` pixels, and not a waste of memory.
  bool fits(Rml::Vector2i want) const
  {
    return (native || (box.x >= want.x && box.y >= want.y)) && (box.x <= want.x * 2 + 64 || box.y <= want.y * 2 + 64);
  }
};

struct ImageElement::Cache {
  struct Key {
    std::string path;
    ImageFit fit;
    int width, height;
    auto operator<=>(const Key&) const = default;
  };
  struct Entry {
    std::weak_ptr<Picture> picture;
    std::shared_ptr<Picture> kept;
  };
  std::map<Key, Entry> entries;
  uint64_t clock = 0;

  std::shared_ptr<Picture> find(const std::string& path, ImageFit fit, Rml::Vector2i want)
  {
    for (auto it = entries.lower_bound({path, fit, 0, 0}); it != entries.end() && it->first.path == path && it->first.fit == fit; ++it)
      if (auto picture = it->second.picture.lock(); picture && !picture->lost && picture->state != Picture::State::Failed && picture->fits(want))
        return picture;
    return nullptr;
  }

  void trim()
  {
    std::erase_if(entries, [](const auto& e) { return e.second.picture.expired(); });
    size_t unused = 0;
    for (const auto& [key, entry] : entries)
      if (entry.kept && entry.kept.use_count() == 1)
        unused += entry.kept->bytes();
    while (unused > kKeepBytes) {
      Entry* oldest = nullptr;
      for (auto& [key, entry] : entries)
        if (entry.kept && entry.kept.use_count() == 1 && (!oldest || entry.kept->lastUse < oldest->kept->lastUse))
          oldest = &entry;
      if (!oldest)
        break;
      unused -= oldest->kept->bytes();
      oldest->kept.reset();
    }
  }
};

ImageElement::Cache& ImageElement::cache()
{
  static Cache cache;
  return cache;
}

void ImageElement::forget(const std::string& path)
{
  for (auto& [key, entry] : cache().entries)
    if (key.path == path) {
      if (const auto picture = entry.picture.lock())
        picture->lost = true;
      entry.kept.reset();
    }
}

void ImageElement::trimCache()
{
  for (auto& [key, entry] : cache().entries)
    entry.kept.reset();
  cache().trim();
}

size_t ImageElement::loadedCount()
{
  return static_cast<size_t>(std::count_if(cache().entries.begin(), cache().entries.end(), [](const auto& e) {
    const auto picture = e.second.picture.lock();
    return picture && picture->good();
  }));
}

bool ImageElement::allowedPath(const std::string& path)
{
  if (path.size() > 4096 || path.find('\0') != std::string::npos)
    return false;
#ifdef _WIN32
  // "C:\..." only: not \\server\share, \\?\, \\.\ or a data stream.
  const auto letter = path.empty() ? 0 : path[0] | 0x20;
  return path.size() > 3 && letter >= 'a' && letter <= 'z' && path[1] == ':' && (path[2] == '\\' || path[2] == '/') &&
         path.find(':', 2) == std::string::npos;
#else
  return path.size() > 1 && path[0] == '/' && !path.starts_with("/dev/") && !path.starts_with("/proc/");
#endif
}

bool ImageElement::GetIntrinsicDimensions(Rml::Vector2f& dimensions, float& ratio)
{
  // The picture is loaded for a size, so it cannot decide that size.
  dimensions = {0, 0};
  ratio = 0;
  return true;
}

void ImageElement::OnAttributeChange(const Rml::ElementAttributes& changed)
{
  Element::OnAttributeChange(changed);
  if (changed.find("src") == changed.end() && changed.find("fit") == changed.end())
    return;
  const std::string path = GetAttribute<Rml::String>("src", "");
  const ImageFit fit = GetAttribute<Rml::String>("fit", "cover") == "contain" ? ImageFit::Contain : ImageFit::Cover;
  if (path == path_ && fit == fit_)
    return;
  path_ = path;
  fit_ = fit;
  shown_.reset();
  wanted_.reset();
  geometry_.Release();
  stale_ = true;
  if (!path_.empty() && !allowedPath(path_)) {
    Rml::Log::Message(Rml::Log::LT_WARNING, "<shard-image> needs an absolute local path, not '%s'", path_.c_str());
    path_.clear();
    report("failed");
  } else {
    report(path_.empty() ? nullptr : "loading");
  }
}

void ImageElement::OnPropertyChange(const Rml::PropertyIdSet& changed)
{
  Element::OnPropertyChange(changed);
  for (const auto id : {Rml::PropertyId::Opacity, Rml::PropertyId::BorderTopLeftRadius, Rml::PropertyId::BorderTopRightRadius,
                        Rml::PropertyId::BorderBottomLeftRadius, Rml::PropertyId::BorderBottomRightRadius})
    stale_ = stale_ || changed.Contains(id);
}

// Attributes may not change while drawing, so this always waits for the loop.
void ImageElement::report(const char* state)
{
  if (state_ == state)
    return;
  state_ = state;
  runtime::post([observer = ElementRef(this)] {
    auto* self = static_cast<ImageElement*>(observer.get());
    if (!self)
      return;
    if (self->state_)
      self->SetAttribute("data-state", self->state_);
    else
      self->RemoveAttribute("data-state");
  });
}

// On screen, or less than half a screen of scrolling away.
bool ImageElement::nearView() const
{
  auto* self = const_cast<ImageElement*>(this);
  Rml::Rectanglei clip;
  if (!Rml::ElementUtilities::GetClippingRegion(self, clip))
    clip = Rml::Rectanglei::FromSize(GetContext()->GetDimensions());
  const Rml::Vector2f at = self->GetAbsoluteOffset(Rml::BoxArea::Border), size = self->GetBox().GetSize(Rml::BoxArea::Border);
  const float marginX = static_cast<float>(clip.Width()) / 2, marginY = static_cast<float>(clip.Height()) / 2;
  return at.x < static_cast<float>(clip.Right()) + marginX && at.x + size.x > static_cast<float>(clip.Left()) - marginX &&
         at.y < static_cast<float>(clip.Bottom()) + marginY && at.y + size.y > static_cast<float>(clip.Top()) - marginY;
}

void ImageElement::request(Rml::Vector2i size)
{
  Cache& all = cache();
  wanted_ = all.find(path_, fit_, size);
  if (wanted_)
    return;
  const Rml::Vector2i box(roundUp(size.x), roundUp(size.y));
  wanted_ = std::make_shared<Picture>();
  wanted_->box = box;
  auto& entry = all.entries[{path_, fit_, box.x, box.y}];
  entry = {wanted_, nullptr};

  Picture* picture = wanted_.get();
  wanted_->job = runtime::background<std::shared_ptr<PixelImage>>(
      [path = path_, box, fit = fit_](const std::atomic<bool>& cancelled) -> std::shared_ptr<PixelImage> {
        std::string bytes;
        auto image = std::make_shared<PixelImage>();
        if (cancelled || !readFile(path, bytes) || cancelled || !decodeImage(bytes.data(), bytes.size(), *image, box.x, box.y, fit))
          return nullptr;
        return image;
      },
      [picture](std::shared_ptr<PixelImage> image) {
        picture->state = image ? Picture::State::Ready : Picture::State::Failed;
        if (!image)
          return;
        picture->size = {image->width, image->height};
        picture->pixels = std::move(image);
      });
}

void ImageElement::OnRender()
{
  Rml::RenderManager* manager = GetRenderManager();
  if (!manager || path_.empty())
    return;
  const Rml::RenderBox box = GetRenderBox(Rml::BoxArea::Content);
  const Rml::Vector2f area = box.GetFillSize();
  const Rml::Vector2i size(Rml::Math::RoundToInteger(area.x), Rml::Math::RoundToInteger(area.y));
  if (size.x <= 0 || size.y <= 0)
    return;
  if (!nearView()) {
    // Scrolled away before it was loaded: let others go first.
    if (wanted_ && wanted_->state == Picture::State::Loading)
      wanted_.reset();
    return;
  }

  if (!wanted_ && (!shown_ || shown_->lost || (shown_->good() && !shown_->fits(size))))
    request(size);
  if (wanted_ && wanted_->state != Picture::State::Loading) {
    if (wanted_->state == Picture::State::Ready || !shown_) {
      shown_ = std::move(wanted_);
      stale_ = true;
    }
    wanted_.reset();
    report(shown_->state == Picture::State::Ready ? "ready" : "failed");
    for (auto& [key, entry] : cache().entries)
      if (shown_->good() && entry.picture.lock() == shown_)
        entry.kept = shown_;
    if (shown_->good() && !shown_->texture) {
      const bool wide = shown_->size.x < shown_->box.x, high = shown_->size.y < shown_->box.y;
      shown_->native = fit_ == ImageFit::Cover ? wide || high : wide && high;
      shown_->texture = manager->MakeCallbackTexture([weak = std::weak_ptr(shown_)](const Rml::CallbackTextureInterface& texture) {
        const auto picture = weak.lock();
        if (!picture || !picture->pixels) {
          if (picture)
            picture->lost = true;
          return false;
        }
        const auto pixels = std::exchange(picture->pixels, nullptr);
        return texture.GenerateTexture({pixels->rgba.data(), pixels->rgba.size()}, picture->size);
      });
    }
    cache().trim();
  }
  if (!shown_ || shown_->state != Picture::State::Ready)
    return;

  shown_->lastUse = ++cache().clock;
  if (stale_) {
    stale_ = false;
    const auto& computed = GetComputedValues();
    const auto alpha = static_cast<Rml::byte>(std::lround(std::clamp(computed.opacity(), 0.f, 1.f) * 255));
    const Rml::ColourbPremultiplied colour(alpha, alpha, alpha, alpha);
    const Rml::Vector2f picture(shown_->size), offset = box.GetFillOffset();
    const float x = area.x / picture.x, y = area.y / picture.y;
    Rml::Mesh mesh;
    if (fit_ == ImageFit::Contain) {
      const Rml::Vector2f drawn = (picture * std::min(x, y)).Round();
      Rml::MeshUtilities::GenerateQuad(mesh, (offset + (area - drawn) * 0.5f).Round(), drawn, colour, {0, 0}, {1, 1});
    } else {
      // A plain background with the visible part of the picture laid over it.
      Rml::MeshUtilities::GenerateBackground(mesh, box, colour);
      const Rml::Vector2f part = area / (picture * std::max(x, y));
      for (Rml::Vertex& vertex : mesh.vertices)
        vertex.tex_coord = (vertex.position - offset) / area * part + (Rml::Vector2f(1, 1) - part) * 0.5f;
    }
    geometry_ = manager->MakeGeometry(std::move(mesh));
  }
  geometry_.Render(GetAbsoluteOffset(Rml::BoxArea::Border).Round(), shown_->texture);
  if (shown_->lost) // found out while drawing; the next frame asks for it again
    runtime::post([] {});
}

} // namespace shard::ui
