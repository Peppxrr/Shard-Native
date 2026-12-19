#include "platform/placement.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace shard::ui {

namespace {

constexpr uint64_t kSettle = 300; // milliseconds

int64_t areaOf(const SDL_Rect& r) { return static_cast<int64_t>(r.w) * r.h; }

int64_t overlap(const SDL_Rect& a, const SDL_Rect& b)
{
  const int w = std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x), h = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
  return w > 0 && h > 0 ? static_cast<int64_t>(w) * h : 0;
}

int64_t distance(const SDL_Rect& a, const SDL_Rect& b)
{
  const int64_t x = std::max({a.x - b.x - b.w, b.x - a.x - a.w, 0}), y = std::max({a.y - b.y - b.h, b.y - a.y - a.h, 0});
  return x * x + y * y;
}

bool visible(const SDL_Rect& r, const std::vector<DisplayArea>& displays)
{
  int64_t seen = 0;
  for (const DisplayArea& d : displays)
    seen += overlap(r, d.work);
  return seen * 10 >= areaOf(r) * 9; // Windows counts the invisible border as window
}

// Enough of the title bar to take hold of.
bool reachable(const SDL_Rect& r, const DisplayArea& display)
{
  const auto dp = [&](int n) { return static_cast<int>(std::lround(static_cast<float>(n) * display.scale)); };
  const SDL_Rect& work = display.work;
  const int across = std::min(r.x + r.w, work.x + work.w) - std::max(r.x, work.x);
  return across >= std::min(r.w, dp(120)) && r.y >= work.y - dp(8) && r.y + dp(32) <= work.y + work.h;
}

std::optional<SDL_Rect> readRect(const nlohmann::json& json)
{
  const auto number = [&](const char* key) {
    const auto it = json.find(key);
    return it != json.end() && it->is_number() ? static_cast<int>(std::clamp(it->get<double>(), -100000., 100000.)) : 0;
  };
  const SDL_Rect r = {number("x"), number("y"), number("width"), number("height")};
  return r.w >= 100 && r.h >= 100 ? std::optional(r) : std::nullopt;
}

nlohmann::json toJson(const SDL_Rect& r) { return {{"x", r.x}, {"y", r.y}, {"width", r.w}, {"height", r.h}}; }

} // namespace

std::optional<Placement> readPlacement(const std::string& file)
{
  if (file.empty())
    return std::nullopt;
  std::ifstream in(std::filesystem::u8path(file), std::ios::binary);
  const auto json = in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
  const auto normal = json.is_object() ? readRect(json) : std::nullopt;
  if (!normal)
    return std::nullopt;
  Placement out;
  out.normal = *normal;
  if (const auto it = json.find("snapped"); it != json.end() && it->is_object())
    out.snapped = readRect(*it);
  if (const auto it = json.find("scale"); it != json.end() && it->is_number())
    out.scale = std::clamp(it->get<float>(), 0.f, 10.f);
  if (const auto it = json.find("maximized"); it != json.end() && it->is_boolean())
    out.maximized = it->get<bool>();
  return out;
}

void writePlacement(const std::string& file, const Placement& placement)
{
  if (file.empty())
    return;
  nlohmann::json json = toJson(placement.normal);
  json["maximized"] = placement.maximized;
  json["scale"] = std::round(placement.scale * 100) / 100.0;
  if (placement.snapped)
    json["snapped"] = toJson(*placement.snapped);
  const auto path = std::filesystem::u8path(file);
  auto temporary = path;
  temporary += ".tmp";
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out << json.dump(2);
    if (!out.flush())
      return;
  }
  std::error_code ec;
  std::filesystem::rename(temporary, path, ec);
}

const DisplayArea& displayOf(const SDL_Rect& rect, const std::vector<DisplayArea>& displays)
{
  return *std::max_element(displays.begin(), displays.end(), [&](const DisplayArea& a, const DisplayArea& b) {
    const int64_t onA = overlap(rect, a.work), onB = overlap(rect, b.work);
    return onA != onB ? onA < onB : distance(rect, a.work) > distance(rect, b.work);
  });
}

Placement fitPlacement(Placement placement, const std::vector<DisplayArea>& displays)
{
  if (displays.empty())
    return placement;
  SDL_Rect& r = placement.normal;
  const DisplayArea& display = displayOf(r, displays);
  const SDL_Rect& work = display.work;
  const bool gone = overlap(r, work) == 0;
  const bool rescaled = placement.scale > 0 && std::abs(placement.scale - display.scale) > 0.01f;
  if (rescaled) {
    r.w = static_cast<int>(std::lround(static_cast<float>(r.w) * display.scale / placement.scale));
    r.h = static_cast<int>(std::lround(static_cast<float>(r.h) * display.scale / placement.scale));
  }
  placement.scale = display.scale;
  if (placement.snapped && (rescaled || !visible(*placement.snapped, displays)))
    placement.snapped.reset();

  // Larger than its monitor is fine for a window across several.
  const bool large = (r.w > work.w || r.h > work.h) && !visible(r, displays);
  if (gone || large || !reachable(r, display)) {
    r.w = std::min(r.w, work.w);
    r.h = std::min(r.h, work.h);
    r.x = gone ? work.x + (work.w - r.w) / 2 : std::clamp(r.x, work.x, work.x + work.w - r.w);
    r.y = gone ? work.y + (work.h - r.h) / 2 : std::clamp(r.y, work.y, work.y + work.h - r.h);
  }
  return placement;
}

void FloatingRect::floating(const SDL_Rect& rect, uint64_t milliseconds)
{
  if (!known_)
    settled_ = rect;
  else if (!fixed_ && SDL_RectsEqual(&rect, &current_))
    return;
  else if (!fixed_ && milliseconds - since_ >= kSettle)
    settled_ = current_;
  current_ = rect;
  since_ = milliseconds;
  known_ = true;
  fixed_ = false;
}

void FloatingRect::fixed(uint64_t milliseconds)
{
  if (!fixed_ && milliseconds - since_ >= kSettle)
    settled_ = current_;
  fixed_ = true;
}

} // namespace shard::ui
