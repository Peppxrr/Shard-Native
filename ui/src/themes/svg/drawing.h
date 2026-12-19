// A drawing of a theme, read and measured. Small files can keep the drawing
// library busy for minutes: thousands of layers as large as the picture, a
// pattern in a pattern in a pattern, or long lines that cross each other.
#pragma once

#include <lunasvg/lunasvg.h>

#include <cstdint>
#include <memory>
#include <string>

namespace shard::ui::themes {

class Drawing {
public:
  // Throws css::Unsupported with the reason when the drawing cannot be used.
  explicit Drawing(const std::string& svg);
  ~Drawing();

  double width() const { return document_->width(); }
  double height() const { return document_->height(); }

  // Of the pictures in it, with the copies that are made of them.
  uint64_t picturePixels() const { return pixels_; }

  // Roughly how many milliseconds it takes to draw it `width` by `height` pixels
  // large on an ordinary PC. Throws when parts of it would not fit into memory.
  double drawingTime(double width, double height);

  lunasvg::Bitmap draw(int width, int height) const { return document_->renderToBitmap(width, height); }

private:
  class Parts;

  uint64_t pixels_ = 0;
  std::unique_ptr<lunasvg::Document> document_;
  std::unique_ptr<Parts> parts_;
};

} // namespace shard::ui::themes
