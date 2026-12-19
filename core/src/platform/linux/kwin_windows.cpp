#include "platform/linux/kwin_windows.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace shard::platform::kwin {

namespace {

struct Rect {
  int x = 0, y = 0, width = 0, height = 0;
};

Rect rectOf(const nlohmann::json& item, const char* key)
{
  const auto value = item.find(key);
  if (value == item.end() || !value->is_array() || value->size() != 4)
    return {};
  int v[4] = {};
  for (size_t i = 0; i < 4; i++)
    if ((*value)[i].is_number())
      v[i] = (*value)[i].get<int>();
  return {v[0], v[1], v[2], v[3]};
}

std::string textOf(const nlohmann::json& item, const char* key)
{
  const auto value = item.find(key);
  return value != item.end() && value->is_string() ? value->get<std::string>() : std::string();
}

bool flagOf(const nlohmann::json& item, const char* key, bool missing = false)
{
  const auto value = item.find(key);
  return value != item.end() && value->is_boolean() ? value->get<bool>() : missing;
}

const nlohmann::json& listOf(const nlohmann::json& report, const char* key)
{
  static const nlohmann::json kNone = nlohmann::json::array();
  const auto value = report.find(key);
  return value != report.end() && value->is_array() ? *value : kNone;
}

bool contains(const Output& o, int x, int y) { return x >= o.x && x < o.x + o.width && y >= o.y && y < o.y + o.height; }

TopLevelWindow describe(const nlohmann::json& item, const std::vector<Output>& outputs)
{
  TopLevelWindow w;
  if (const auto pid = item.find("pid"); pid != item.end() && pid->is_number_unsigned())
    w.pid = pid->get<uint32_t>();
  w.title = textOf(item, "caption");
  w.cls = textOf(item, "cls");
  const Rect client = rectOf(item, "client");
  w.x = client.x;
  w.y = client.y;
  w.width = client.width;
  w.height = client.height;
  w.minimized = flagOf(item, "minimized");
  w.fullscreen = flagOf(item, "fullScreen");
  const bool hidden = flagOf(item, "hidden");
  const bool onDesktop = flagOf(item, "desktop", true);
  // Normal application windows and dialogs, not docks, panels, OSDs and
  // notifications (KWin's specialWindow) or helper surfaces without a taskbar
  // entry (like WS_EX_TOOLWINDOW, for example the Xwayland Video Bridge), and
  // only on the current virtual desktop, like a non-cloaked Win32 window.
  w.eligible = !flagOf(item, "special") && (flagOf(item, "normal") || flagOf(item, "dialog")) &&
               !flagOf(item, "skipTaskbar") && !hidden && onDesktop;

  double scale = 1.0;
  for (const auto& o : outputs) {
    w.onScreen = w.onScreen || (w.x < o.x + o.width && w.x + w.width > o.x && w.y < o.y + o.height && w.y + w.height > o.y);
    if (contains(o, w.x + w.width / 2, w.y + w.height / 2))
      scale = o.scale;
  }
  if (outputs.empty())
    w.onScreen = w.width > 0 && w.height > 0;
  w.onScreen = w.onScreen && !hidden && onDesktop;
  w.area = static_cast<long>(static_cast<double>(w.width) * w.height * scale * scale);
  w.captureable = w.eligible && !w.minimized && w.onScreen && w.area >= 320L * 200L;
  return w;
}

} // namespace

std::optional<Report> parseReport(const std::string& json, WindowHandles& handles)
{
  const auto payload = nlohmann::json::parse(json, nullptr, false);
  if (!payload.is_object())
    return std::nullopt;
  Report report;
  for (const auto& item : listOf(payload, "outputs")) {
    if (!item.is_object())
      continue;
    const Rect rect = rectOf(item, "geometry");
    Output o{textOf(item, "name"), rect.x, rect.y, rect.width, rect.height, 1.0};
    if (const auto scale = item.find("scale"); scale != item.end() && scale->is_number() && scale->get<double>() > 0)
      o.scale = scale->get<double>();
    report.outputs.push_back(std::move(o));
  }
  for (const auto& item : listOf(payload, "windows")) {
    if (!item.is_object())
      continue;
    const std::string id = textOf(item, "id");
    // KWin may mark minimized windows hidden as well; those stay listed, like
    // iconic windows on Windows.
    if (id.empty() || (flagOf(item, "hidden") && !flagOf(item, "minimized")))
      continue;
    TopLevelWindow window = describe(item, report.outputs);
    window.handle = handles.of(id);
    if (flagOf(item, "active"))
      report.foregroundPid = window.pid;
    report.windows.push_back(std::move(window));
  }
  return report;
}

std::vector<Output> sortedOutputs(std::vector<Output> outputs)
{
  std::sort(outputs.begin(), outputs.end(),
            [](const Output& a, const Output& b) { return std::tie(a.x, a.y, a.name) < std::tie(b.x, b.y, b.name); });
  return outputs;
}

int outputOf(const std::vector<Output>& sorted, const TopLevelWindow& window)
{
  for (size_t i = 0; i < sorted.size(); i++)
    if (contains(sorted[i], window.x + window.width / 2, window.y + window.height / 2))
      return static_cast<int>(i);
  return -1;
}

std::optional<CaptureSize> clientSize(const std::vector<Output>& sorted, const TopLevelWindow& window)
{
  if (window.width <= 0 || window.height <= 0)
    return std::nullopt;
  const int index = outputOf(sorted, window);
  const double scale = index >= 0 ? sorted[static_cast<size_t>(index)].scale : 1.0;
  return CaptureSize{static_cast<uint32_t>(std::lround(window.width * scale)),
                     static_cast<uint32_t>(std::lround(window.height * scale))};
}

capture::WindowSceneCrop streamCrop(const std::vector<Output>& sorted, int streamOutput, const TopLevelWindow& window,
                                    uint32_t streamWidth, uint32_t streamHeight)
{
  capture::WindowSceneCrop crop;
  if (!streamWidth || !streamHeight || window.minimized || window.fullscreen || window.width <= 0 ||
      window.height <= 0)
    return crop;
  const int index = outputOf(sorted, window);
  if (index < 0 || index != streamOutput)
    return crop;
  const Output& o = sorted[static_cast<size_t>(index)];
  if (o.width <= 0 || o.height <= 0)
    return crop;
  const double scaleX = static_cast<double>(streamWidth) / o.width;
  const double scaleY = static_cast<double>(streamHeight) / o.height;
  // The user may have picked another screen in the dialog; its shape gives that
  // away unless the monitors are identical.
  if (std::abs(scaleX - o.scale) > 0.02 || std::abs(scaleY - o.scale) > 0.02)
    return crop;
  const auto pixels = [](double value, uint32_t limit) {
    return static_cast<uint32_t>(std::clamp<double>(std::round(value), 0.0, limit));
  };
  const uint32_t left = pixels((window.x - o.x) * scaleX, streamWidth);
  const uint32_t top = pixels((window.y - o.y) * scaleY, streamHeight);
  const uint32_t right = pixels((window.x - o.x + window.width) * scaleX, streamWidth);
  const uint32_t bottom = pixels((window.y - o.y + window.height) * scaleY, streamHeight);
  const CaptureSize visible{right > left ? right - left : 0, bottom > top ? bottom - top : 0};
  if (!visible.valid())
    return crop;
  return {true, left, top, streamWidth - right, streamHeight - bottom, visible};
}

} // namespace shard::platform::kwin
