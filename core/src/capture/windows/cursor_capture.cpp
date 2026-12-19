// Derived from OBS Studio 32.2.1 plugins/win-capture/cursor-capture.c,
// GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS Studio contributors.
#include "capture/windows/cursor_capture.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace shard {

namespace {

struct Bitmaps {
  ICONINFO info = {};
  ~Bitmaps()
  {
    if (info.hbmColor)
      DeleteObject(info.hbmColor);
    if (info.hbmMask)
      DeleteObject(info.hbmMask);
  }
};

bool maskBit(const uint8_t* mask, uint32_t stride, uint32_t x, uint32_t y)
{
  return (mask[size_t{stride} * y + x / 8] >> (7 - x % 8)) & 1;
}

std::vector<uint8_t> maskBits(HBITMAP bitmap, BITMAP& description)
{
  if (!bitmap || !GetObjectW(bitmap, sizeof(description), &description) || description.bmWidth <= 0 ||
      description.bmHeight <= 0)
    return {};
  std::vector<uint8_t> bits(static_cast<size_t>(description.bmWidthBytes) * description.bmHeight);
  if (GetBitmapBits(bitmap, static_cast<LONG>(bits.size()), bits.data()) != static_cast<LONG>(bits.size()))
    return {};
  return bits;
}

bool readColor(const ICONINFO& info, CursorImage& image)
{
  BITMAP color = {};
  if (!info.hbmColor || !GetObjectW(info.hbmColor, sizeof(color), &color) || color.bmWidth <= 0 || color.bmHeight <= 0)
    return false;
  image.width = static_cast<uint32_t>(color.bmWidth);
  image.height = static_cast<uint32_t>(color.bmHeight);
  image.pixels.resize(size_t{image.width} * image.height * 4);

  BITMAPINFO format = {};
  format.bmiHeader.biSize = sizeof(format.bmiHeader);
  format.bmiHeader.biWidth = color.bmWidth;
  format.bmiHeader.biHeight = -color.bmHeight; // top-down
  format.bmiHeader.biPlanes = 1;
  format.bmiHeader.biBitCount = 32;
  format.bmiHeader.biCompression = BI_RGB;
  const HDC dc = GetDC(nullptr);
  const int rows = GetDIBits(dc, info.hbmColor, 0, image.height, image.pixels.data(), &format, DIB_RGB_COLORS);
  ReleaseDC(nullptr, dc);
  if (rows != color.bmHeight) {
    image.pixels.clear();
    return false;
  }

  // Cursors without an alpha channel mark their transparent pixels in the mask.
  bool hasAlpha = false;
  for (size_t i = 3; i < image.pixels.size() && !hasAlpha; i += 4)
    hasAlpha = image.pixels[i] != 0;
  if (!hasAlpha) {
    BITMAP mask = {};
    const auto bits = maskBits(info.hbmMask, mask);
    for (uint32_t y = 0; y < image.height; ++y)
      for (uint32_t x = 0; x < image.width; ++x) {
        const bool transparent = !bits.empty() && static_cast<LONG>(y) < mask.bmHeight &&
                                 static_cast<LONG>(x) < mask.bmWidth &&
                                 maskBit(bits.data(), static_cast<uint32_t>(mask.bmWidthBytes), x, y);
        image.pixels[(size_t{image.width} * y + x) * 4 + 3] = transparent ? 0 : 0xFF;
      }
  }
  return true;
}

} // namespace

std::vector<uint8_t> cursorPixelsFromMask(const uint8_t* mask, uint32_t stride, uint32_t width, uint32_t height)
{
  std::vector<uint8_t> pixels(size_t{width} * height * 4);
  const uint8_t* xorMask = mask + size_t{stride} * height;
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) {
      const bool andBit = maskBit(mask, stride, x, y);
      const bool xorBit = maskBit(xorMask, stride, x, y);
      // Blended as src * (1 - dst) + dst * (1 - alpha):
      const uint32_t pixel = andBit ? (xorBit ? 0xFFFFFFFFu  // 1 - dst: inverted
                                              : 0x00000000u) // dst: transparent
                                    : (xorBit ? 0x00FFFFFFu  // 1: always white
                                              : 0xFF000000u); // 0: always black
      std::memcpy(&pixels[(size_t{width} * y + x) * 4], &pixel, sizeof(pixel));
    }
  return pixels;
}

CursorImage readCursorImage(HCURSOR cursor)
{
  CursorImage image;
  // The copy keeps the shape alive when its owner destroys the cursor.
  const HICON copy = cursor ? CopyIcon(cursor) : nullptr;
  if (!copy)
    return image;
  Bitmaps bitmaps;
  if (GetIconInfo(copy, &bitmaps.info)) {
    image.hotspotX = static_cast<int32_t>(bitmaps.info.xHotspot);
    image.hotspotY = static_cast<int32_t>(bitmaps.info.yHotspot);
    if (!readColor(bitmaps.info, image)) {
      BITMAP mask = {};
      const auto bits = maskBits(bitmaps.info.hbmMask, mask);
      if (!bits.empty() && mask.bmHeight >= 2) {
        image.monochrome = true;
        image.width = static_cast<uint32_t>(mask.bmWidth);
        image.height = static_cast<uint32_t>(mask.bmHeight / 2);
        image.pixels =
            cursorPixelsFromMask(bits.data(), static_cast<uint32_t>(mask.bmWidthBytes), image.width, image.height);
      }
    }
  }
  DestroyIcon(copy);
  return image;
}

void CursorCapture::update(ID3D11Device* device, ID3D11DeviceContext* context)
{
  CURSORINFO info = {};
  info.cbSize = sizeof(info);
  if (!GetCursorInfo(&info)) {
    showing_ = false;
    return;
  }
  position_ = info.ptScreenPos;
  // Games hide the pointer for mouse look without changing its shape, so this
  // is checked every time (OBS only looks when the handle changes).
  showing_ = info.flags == CURSOR_SHOWING;
  if (!showing_ || info.hCursor == cursor_)
    return;
  cursor_ = info.hCursor;
  const CursorImage image = readCursorImage(info.hCursor);
  hasShape_ = image.valid() && upload(device, context, image);
}

bool CursorCapture::upload(ID3D11Device* device, ID3D11DeviceContext* context, const CursorImage& image)
{
  auto it = std::find_if(textures_.begin(), textures_.end(), [&](const CachedTexture& cached) {
    return cached.width == image.width && cached.height == image.height;
  });
  if (it == textures_.end()) {
    CachedTexture created;
    created.width = image.width;
    created.height = image.height;
    const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_B8G8R8A8_UNORM, image.width, image.height, 1, 1,
                                     D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &created.texture)) ||
        FAILED(device->CreateShaderResourceView(created.texture.Get(), nullptr, &created.view)))
      return false;
    it = textures_.insert(textures_.end(), std::move(created));
  }
  D3D11_MAPPED_SUBRESOURCE map = {};
  if (FAILED(context->Map(it->texture.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
    return false;
  const size_t row = size_t{image.width} * 4;
  for (uint32_t y = 0; y < image.height; ++y)
    std::memcpy(static_cast<uint8_t*>(map.pData) + size_t{map.RowPitch} * y, image.pixels.data() + row * y, row);
  context->Unmap(it->texture.Get(), 0);
  current_ = static_cast<size_t>(it - textures_.begin());
  hotspotX_ = image.hotspotX;
  hotspotY_ = image.hotspotY;
  monochrome_ = image.monochrome;
  return true;
}

bool CursorCapture::overlay(POINT origin, uint32_t shownWidth, uint32_t shownHeight, uint32_t width, uint32_t height,
                            CursorOverlay& out) const
{
  if (!showing_ || !hasShape_ || !shownWidth || !shownHeight)
    return false;
  const LONG x = position_.x - origin.x, y = position_.y - origin.y;
  if (x < 0 || y < 0 || x > static_cast<LONG>(shownWidth) || y > static_cast<LONG>(shownHeight))
    return false;
  const CachedTexture& texture = textures_[current_];
  const double scaleX = static_cast<double>(width) / shownWidth, scaleY = static_cast<double>(height) / shownHeight;
  out.texture.handle = texture.view.Get();
  out.x = static_cast<int32_t>(std::lround((x - hotspotX_) * scaleX));
  out.y = static_cast<int32_t>(std::lround((y - hotspotY_) * scaleY));
  out.width = static_cast<uint32_t>(std::max(1L, std::lround(texture.width * scaleX)));
  out.height = static_cast<uint32_t>(std::max(1L, std::lround(texture.height * scaleY)));
  out.invert = monochrome_;
  return true;
}

void CursorCapture::releaseGpu()
{
  textures_.clear();
  hasShape_ = false;
  cursor_ = nullptr; // read and upload the shape again on the next device
}

} // namespace shard
