#include "themes/theme_files.h"

#include "services/image_file.h"
#include "services/text.h"
#include "themes/css/syntax.h"
#include "themes/file_kind.h"
#include "themes/svg/drawing.h"
#include "themes/theme_fonts.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace shard::ui::themes {

namespace {

constexpr std::string_view kLocal = "shard-theme://local/";
constexpr size_t kMaxFile = 10 * 1024 * 1024;
constexpr size_t kMaxSvg = 1024 * 1024;
constexpr int kMaxFiles = 128;
// Fonts stay in memory until the app ends.
constexpr size_t kMaxFonts = 32;
constexpr size_t kMaxFontBytes = 32 * 1024 * 1024;
constexpr double kMaxSide = 2048;
// Drawings that fill an element are drawn at least this large, if they can be.
constexpr double kGoodSide = 512;
// Icons are small. This is for the largest ones on a screen with large text.
constexpr double kIconSide = 128;
constexpr double kMaxIconTime = 50;

int hexDigit(char c)
{
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

std::string percentDecode(std::string_view text)
{
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && hexDigit(text[i + 1]) >= 0 && hexDigit(text[i + 2]) >= 0) {
      out += static_cast<char>(hexDigit(text[i + 1]) * 16 + hexDigit(text[i + 2]));
      i += 2;
    } else {
      out += text[i];
    }
  }
  return out;
}

// "data:image/svg+xml;base64,..." or with the text as it is.
std::string dataBytes(const std::string& address)
{
  const size_t comma = address.find(',');
  if (comma == std::string::npos)
    throw css::Unsupported("The data cannot be read.");
  const std::string head = css::lower(std::string_view(address).substr(0, comma));
  const std::string body = percentDecode(std::string_view(address).substr(comma + 1));
  return head.ends_with(";base64") ? decodeBase64(body) : body;
}

// Writing a drawn picture as a file and reading it again, in milliseconds.
constexpr double kStorePixel = 60e-6;

const char* extension(FileKind kind)
{
  switch (kind) {
  case FileKind::Png: return ".png";
  case FileKind::Jpeg: return ".jpg";
  case FileKind::Gif: return ".gif";
  case FileKind::WebP: return ".webp";
  default: return "";
  }
}

} // namespace

std::string localAddress(const std::string& path)
{
  std::string out(kLocal);
  for (const char c : path) {
    if (std::string_view("%#?\"\\ ").find(c) == std::string_view::npos) {
      out += c;
    } else {
      char encoded[4];
      std::snprintf(encoded, sizeof(encoded), "%%%02X", static_cast<unsigned char>(c));
      out += encoded;
    }
  }
  return out;
}

std::optional<std::string> localPath(const std::string& address)
{
  if (!address.starts_with(kLocal))
    return std::nullopt;
  return percentDecode(std::string_view(address).substr(kLocal.size(), address.find_first_of("?#") - kLocal.size()));
}

ThemeFiles::ThemeFiles(const ThemeStore* store, const RemoteFiles* remote, const std::map<std::string, std::string>& failed, std::filesystem::path stage, float scale)
    : store_(store), remote_(remote), failed_(failed), stage_(std::move(stage)), scale_(std::clamp(scale, 1.f, 4.f))
{
}

ThemeFiles::~ThemeFiles()
{
  std::error_code ec;
  std::filesystem::remove_all(stage_, ec);
}

std::string ThemeFiles::read(const std::string& address, RemoteKind kind)
{
  if (const auto path = localPath(address)) {
    if (!store_ || !store_->exists(*path))
      throw css::Unsupported("There is no such file in the Themes folder.");
    try {
      return kind == RemoteKind::Sheet ? store_->readText(*path) : store_->readAsset(*path);
    } catch (const std::exception& error) {
      throw css::Unsupported(error.what());
    }
  }
  const std::string start = css::lower(std::string_view(address).substr(0, 8));
  if (start.starts_with("data:"))
    return dataBytes(address);
  if (start != "https://" && !start.starts_with("//"))
    throw css::Unsupported("Only files of the theme and https addresses can be used.");
  const std::string url = start.starts_with("//") ? "https:" + address : address;
  if (!remote_ || !parseHttpsUrl(url))
    throw css::Unsupported("Only https addresses of public servers can be used.");
  remoteUsed_.emplace(url, kind);
  if (auto bytes = remote_->cached(url, kind))
    return std::move(*bytes);
  const auto reason = failed_.find(url);
  throw css::Unsupported(reason == failed_.end() || reason->second.empty() ? "The file has not been downloaded yet." : reason->second);
}

std::string ThemeFiles::store(const std::string& name, const std::string& bytes)
{
  std::error_code ec;
  const auto file = stage_ / services::toPath(name);
  std::filesystem::create_directories(file.parent_path(), ec);
  std::string error;
  if (!services::writeFileAtomic(services::fromPath(file), bytes, error))
    throw css::Unsupported("The file cannot be prepared: " + error);
  return name;
}

std::string ThemeFiles::sheet(const std::string& address) { return read(address, RemoteKind::Sheet); }

void ThemeFiles::exhaust(const char* reason)
{
  exhausted_ = true;
  throw css::Unsupported(reason);
}

void ThemeFiles::countPixels(uint64_t pixels)
{
  if (pixels == 0)
    throw css::Unsupported("The picture cannot be read.");
  if (pixels > kMaxPixels)
    throw css::Unsupported("The picture has too many pixels.");
  if (pixels > pixelsLeft_)
    exhaust("The pictures of the theme have too many pixels together.");
  pixelsLeft_ -= pixels;
}

// As PNG, `size` pixels large; 0 keeps the proportions.
std::vector<uint8_t> ThemeFiles::draw(const std::string& svg, PictureSize size)
{
  if (svg.size() > kMaxSvg)
    throw css::Unsupported("The drawing is too large.");
  Drawing drawing(svg);
  double width = size.width, height = size.height;
  const bool natural = width <= 0 && height <= 0;
  if (natural) {
    width = drawing.width();
    height = drawing.height();
  } else if (width <= 0) {
    width = height * drawing.width() / drawing.height();
  } else if (height <= 0) {
    height = width * drawing.height() / drawing.width();
  }
  const auto resize = [&](double side) {
    const double by = side / std::max(width, height);
    width *= by;
    height *= by;
  };
  // It will be as large as the element, so draw enough pixels for that.
  if (natural && size.stretched)
    resize(std::clamp(std::max(width, height) * scale_, kGoodSide, kMaxSide));
  else if (std::max(width, height) > kMaxSide)
    resize(kMaxSide);
  width = std::max(1.0, std::round(width));
  height = std::max(1.0, std::round(height));

  const auto time = [&] { return drawing.drawingTime(width, height) + width * height * kStorePixel; };
  double needed = time();
  while (needed > timeLeft_ && natural && size.stretched && std::max(width, height) > kGoodSide) {
    resize(std::max(kGoodSide, std::max(width, height) / 2));
    width = std::max(1.0, std::round(width));
    height = std::max(1.0, std::round(height));
    needed = time();
  }
  if (needed > timeLeft_)
    exhaust("The drawing takes too long to draw.");
  countPixels(static_cast<uint64_t>(width * height) + drawing.picturePixels());
  timeLeft_ -= needed;

  const lunasvg::Bitmap bitmap = drawing.draw(static_cast<int>(width), static_cast<int>(height));
  if (bitmap.isNull())
    throw css::Unsupported("The drawing cannot be drawn.");
  // Premultiplied BGRA to straight.
  media::Image image{bitmap.width(), bitmap.height(), {}};
  image.bgra.reserve(static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * 4);
  for (int y = 0; y < image.height; ++y)
    for (int x = 0; x < image.width; ++x) {
      const uint8_t* pixel = bitmap.data() + static_cast<ptrdiff_t>(bitmap.stride()) * y + static_cast<ptrdiff_t>(x) * 4;
      const int alpha = pixel[3];
      for (int c = 0; c < 3; ++c)
        image.bgra.push_back(static_cast<uint8_t>(alpha ? std::min(255, (pixel[c] * 255 + alpha / 2) / alpha) : 0));
      image.bgra.push_back(static_cast<uint8_t>(alpha));
    }
  return services::encodePng(image);
}

std::string ThemeFiles::picture(const std::string& address, PictureSize size)
{
  const std::string key = address + " " + std::to_string(size.width) + " " + std::to_string(size.height) + (size.stretched ? " stretched" : "");
  if (const auto known = pictures_.find(key); known != pictures_.end())
    return known->second;
  if (pictures_.size() >= kMaxFiles)
    exhaust("The theme uses too many pictures.");

  std::string bytes = read(address, RemoteKind::Asset);
  const FileKind kind = fileKind(bytes);
  if (!isPicture(kind))
    throw css::Unsupported("This is not a PNG, JPEG, WebP, GIF or SVG picture.");
  if (bytes.size() > kMaxFile)
    throw css::Unsupported("The picture is too large.");
  std::string type = extension(kind);
  if (kind == FileKind::Svg) {
    const std::vector<uint8_t> png = draw(bytes, size);
    bytes.assign(png.begin(), png.end());
    type = ".png";
  } else if (size.width > 0 || size.height > 0) {
    throw css::Unsupported("Only drawings can be given a size. Use \"contain\" or \"cover\".");
  } else {
    countPixels(pixelCount(bytes));
  }
  // From the root: RmlUi looks for pictures beside the document otherwise.
  return pictures_[key] = "/" + store("theme/" + std::to_string(pictures_.size()) + type, bytes);
}

void ThemeFiles::icon(const std::string& file, const std::string& address)
{
  if (file.empty() || !std::all_of(file.begin(), file.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }))
    throw css::Unsupported("There is no such icon.");
  auto known = drawings_.find(address);
  if (known == drawings_.end())
    known = drawings_.emplace(address, iconDrawing(address)).first;
  store("icons/" + file + ".svg", known->second);
  icons_[file] = known->second;
}

std::string ThemeFiles::iconDrawing(const std::string& address)
{
  const std::string bytes = read(address, RemoteKind::Asset);
  const FileKind kind = fileKind(bytes);
  std::string svg;
  if (kind == FileKind::Svg) {
    svg = bytes;
  } else if (kind == FileKind::Png || kind == FileKind::Jpeg) {
    svg = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><image width="24" height="24" href="data:image/)" +
          std::string(kind == FileKind::Png ? "png" : "jpeg") + ";base64," + encodeBase64(bytes) + R"("/></svg>)";
  } else {
    throw css::Unsupported("An icon has to be an SVG, PNG or JPEG picture.");
  }
  if (svg.size() > kMaxSvg * 2)
    throw css::Unsupported("The picture is too large.");
  Drawing drawing(svg);
  const double time = drawing.drawingTime(kIconSide, kIconSide);
  if (time > kMaxIconTime)
    throw css::Unsupported("The drawing takes too long to draw.");
  if (time > timeLeft_)
    exhaust("The drawing takes too long to draw.");
  if (const uint64_t pixels = drawing.picturePixels())
    countPixels(pixels);
  timeLeft_ -= time;
  return svg;
}

std::set<std::string> ThemeFiles::coloredIcons() const
{
  std::set<std::string> colored;
  for (const auto& [name, svg] : icons_)
    if (css::lower(svg).find("currentcolor") == std::string::npos)
      colored.insert(name);
  return colored;
}

std::string ThemeFiles::fontFace(const std::string& address, const std::string&, const std::string& style, const std::string& weight)
{
  const std::string bytes = read(address, RemoteKind::Asset);
  if (!isFont(fileKind(bytes)))
    throw css::Unsupported("This is not a font.");
  if (bytes.size() > kMaxFile)
    throw css::Unsupported("The font is too large.");
  if (!fonts_.count(address)) {
    if (fonts_.size() >= kMaxFonts || fontBytes_ + bytes.size() > kMaxFontBytes)
      exhaust("The theme uses too many fonts.");
    fonts_.insert(address);
    fontBytes_ += bytes.size();
  }
  const std::string name = loadThemeFont(bytes, style, weight);
  if (name.empty())
    throw css::Unsupported("The font cannot be read.");
  return name;
}

std::string ThemeFiles::family(const std::vector<std::string>& names)
{
  const std::string name = chooseFontFamily(names, lookups_);
  if (name.empty())
    throw css::Unsupported("None of these fonts is installed.");
  return name;
}

} // namespace shard::ui::themes
