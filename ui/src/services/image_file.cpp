#include "services/image_file.h"

#include "services/text.h"

#include <zlib.h>

#include <algorithm>
#include <cmath>

namespace shard::ui::services {

namespace {

void put32(std::vector<uint8_t>& out, uint32_t value)
{
  for (int shift = 24; shift >= 0; shift -= 8)
    out.push_back(static_cast<uint8_t>(value >> shift));
}

void putChunk(std::vector<uint8_t>& out, const char (&type)[5], const uint8_t* data, size_t size)
{
  put32(out, static_cast<uint32_t>(size));
  const size_t start = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data, data + size);
  put32(out, static_cast<uint32_t>(crc32(0, out.data() + start, static_cast<uInt>(out.size() - start))));
}

} // namespace

std::vector<uint8_t> encodePng(const media::Image& image)
{
  if (image.width <= 0 || image.height <= 0 ||
      image.bgra.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * 4)
    return {};
  const size_t stride = static_cast<size_t>(image.width) * 4;
  // One filter for every row ("up") keeps the encoder tiny and still shrinks
  // icons and gradients well.
  std::vector<uint8_t> raw;
  raw.reserve((stride + 1) * static_cast<size_t>(image.height));
  std::vector<uint8_t> previous(stride, 0), row(stride);
  for (int y = 0; y < image.height; ++y) {
    const uint8_t* in = image.bgra.data() + static_cast<size_t>(y) * stride;
    for (size_t x = 0; x < stride; x += 4) {
      row[x] = in[x + 2];
      row[x + 1] = in[x + 1];
      row[x + 2] = in[x];
      row[x + 3] = in[x + 3];
    }
    raw.push_back(2);
    for (size_t x = 0; x < stride; ++x)
      raw.push_back(static_cast<uint8_t>(row[x] - previous[x]));
    previous.swap(row);
  }
  uLongf size = compressBound(static_cast<uLong>(raw.size()));
  std::vector<uint8_t> packed(size);
  if (compress2(packed.data(), &size, raw.data(), static_cast<uLong>(raw.size()), 6) != Z_OK)
    return {};

  std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
  std::vector<uint8_t> header;
  put32(header, static_cast<uint32_t>(image.width));
  put32(header, static_cast<uint32_t>(image.height));
  header.insert(header.end(), {8, 6, 0, 0, 0}); // 8-bit RGBA, no interlace
  putChunk(out, "IHDR", header.data(), header.size());
  putChunk(out, "IDAT", packed.data(), size);
  putChunk(out, "IEND", nullptr, 0);
  return out;
}

bool writePng(const media::Image& image, const std::string& path, std::string& error)
{
  const auto data = encodePng(image);
  if (data.empty()) {
    error = "Invalid image";
    return false;
  }
  return writeFileAtomic(path, std::string_view(reinterpret_cast<const char*>(data.data()), data.size()), error);
}

media::Image scaleToFit(const media::Image& image, int maxWidth, int maxHeight)
{
  if (image.width <= 0 || image.height <= 0 || maxWidth <= 0 || maxHeight <= 0)
    return {};
  const double scale = std::min({1.0, static_cast<double>(maxWidth) / image.width,
                                 static_cast<double>(maxHeight) / image.height});
  if (scale >= 1.0)
    return image;
  media::Image out;
  out.width = std::max(1, static_cast<int>(std::lround(image.width * scale)));
  out.height = std::max(1, static_cast<int>(std::lround(image.height * scale)));
  out.bgra.resize(static_cast<size_t>(out.width) * static_cast<size_t>(out.height) * 4);
  for (int y = 0; y < out.height; ++y) {
    const int y0 = y * image.height / out.height;
    const int y1 = std::max(y0 + 1, (y + 1) * image.height / out.height);
    for (int x = 0; x < out.width; ++x) {
      const int x0 = x * image.width / out.width;
      const int x1 = std::max(x0 + 1, (x + 1) * image.width / out.width);
      uint32_t sum[4] = {};
      for (int sy = y0; sy < y1; ++sy) {
        const uint8_t* in = image.bgra.data() + (static_cast<size_t>(sy) * image.width + x0) * 4;
        for (int sx = x0; sx < x1; ++sx, in += 4)
          for (int c = 0; c < 4; ++c)
            sum[c] += in[c];
      }
      const uint32_t count = static_cast<uint32_t>((y1 - y0) * (x1 - x0));
      uint8_t* target = out.bgra.data() + (static_cast<size_t>(y) * out.width + x) * 4;
      for (int c = 0; c < 4; ++c)
        target[c] = static_cast<uint8_t>((sum[c] + count / 2) / count);
    }
  }
  return out;
}

} // namespace shard::ui::services
