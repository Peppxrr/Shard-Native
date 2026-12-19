// <shard-image src="C:/clips/cover.jpg"/>: a picture file from anywhere on the
// user's disks, such as a thumbnail or game artwork. Pictures that belong to
// the app or a theme use <img> with a path below the asset folder.
//
// The file is read and scaled to about the shown size on a worker thread, only
// once the element is near the visible area, and not at all if it leaves again
// before its turn. fit="contain" shows the whole picture; by default it covers
// the box like object-fit: cover. A border-radius on the element itself clips
// the picture and is much cheaper than one on a parent with overflow: hidden.
//
// data-state is "loading", "ready" or "failed", and missing without a src.
#pragma once

#include "render/image_decode.h"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Geometry.h>

#include <memory>
#include <string>

namespace shard::ui {

class ImageElement final : public Rml::Element {
public:
  explicit ImageElement(const Rml::String& tag) : Rml::Element(tag) {}

  // The file was replaced: elements showing it load it again.
  static void forget(const std::string& path);
  // Drops pictures nothing shows at the moment.
  static void trimCache();
  // For tests: pictures in memory, shown or not.
  static size_t loadedCount();

  // Whether a src may be read: an absolute path on a local drive. Network and
  // device paths would let a picture open connections or hang the app.
  static bool allowedPath(const std::string& path);

protected:
  bool GetIntrinsicDimensions(Rml::Vector2f& dimensions, float& ratio) override;
  void OnRender() override;
  void OnResize() override { stale_ = true; }
  void OnAttributeChange(const Rml::ElementAttributes& changed) override;
  void OnPropertyChange(const Rml::PropertyIdSet& changed) override;

private:
  struct Picture;
  struct Cache;
  static Cache& cache();
  bool nearView() const;
  void request(Rml::Vector2i size);
  void report(const char* state);

  // What is on screen, and its replacement while that is loading.
  std::shared_ptr<Picture> shown_, wanted_;
  Rml::Geometry geometry_;
  std::string path_;
  ImageFit fit_ = ImageFit::Cover;
  const char* state_ = nullptr;
  bool stale_ = true;
};

} // namespace shard::ui
