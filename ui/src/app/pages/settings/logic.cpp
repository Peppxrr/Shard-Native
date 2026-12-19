#include "app/pages/settings/logic.h"

#include "app/format.h"
#include "services/text.h"
#include "shard/policy/replay_policy.h"

#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

namespace shard::ui::app::settings {

const std::vector<Section>& sections()
{
  static const std::vector<Section> all = {
      {"appearance", "Appearance", "paintbrush"}, {"capture", "Capture", "video"}, {"video", "Video", "monitor"},
      {"export", "Export", "export"},             {"audio", "Audio", "volume-2"},  {"hotkeys", "Shortcuts", "key"},
      {"storage", "Storage", "hard-drive"},       {"app", "App", "power"},
  };
  return all;
}

std::string sectionOr(const std::string& id, const std::string& fallback)
{
  for (const Section& section : sections())
    if (id == section.id)
      return id;
  return fallback;
}

// --- unsaved changes ---------------------------------------------------------

bool same(const contract::Settings& a, const contract::Settings& b) { return contract::toJson(a) == contract::toJson(b); }

namespace {

nlohmann::json rebaseJson(const nlohmann::json& draft, const nlohmann::json& before, const nlohmann::json& after)
{
  if (draft == before)
    return after;
  if (after == before || !draft.is_object() || !before.is_object() || !after.is_object())
    return draft;
  nlohmann::json out = after;
  for (const auto& [key, value] : draft.items())
    out[key] = rebaseJson(value, before.value(key, nlohmann::json()), after.value(key, nlohmann::json()));
  return out;
}

} // namespace

contract::Settings rebase(const contract::Settings& draft, const contract::Settings& before, const contract::Settings& after)
{
  return contract::fromJson(rebaseJson(contract::toJson(draft), contract::toJson(before), contract::toJson(after)));
}

void Draft::edit(const std::function<void(contract::Settings&)>& change)
{
  contract::Settings next = value_;
  change(next);
  value_ = policy::reconcileReplaySettings(next, value_);
  dirty_ = !same(saved_, value_);
}

void Draft::discard()
{
  value_ = saved_;
  dirty_ = false;
}

void Draft::savedElsewhere(const contract::Settings& next)
{
  value_ = dirty_ ? rebase(value_, saved_, next) : next;
  saved_ = next;
  dirty_ = !same(saved_, value_);
}

void Draft::savedAs(const contract::Settings& request, const contract::Settings& stored)
{
  if (same(value_, request))
    value_ = saved_ = stored;
  else
    savedElsewhere(stored);
  dirty_ = !same(saved_, value_);
}

// --- search ------------------------------------------------------------------

bool matches(const std::string& query, const std::string& text)
{
  const std::string words = services::lowerText(query), where = services::lowerText(text);
  for (size_t at = 0; at < words.size();) {
    const size_t start = words.find_first_not_of(" \t", at);
    if (start == std::string::npos)
      break;
    const size_t end = std::min(words.find_first_of(" \t", start), words.size());
    if (where.find(words.substr(start, end - start)) == std::string::npos)
      return false;
    at = end;
  }
  return true;
}

// --- columns -----------------------------------------------------------------

int columnsFor(float width)
{
  return std::clamp(static_cast<int>(width / 520), 1, width > 3200 ? 4 : 3);
}

float flow(const std::vector<Block>& blocks, int columns, float gap, std::vector<Place>& places)
{
  std::vector<float> bottoms(static_cast<size_t>(std::max(1, columns)), 0.f);
  places.clear();
  float height = 0;
  for (const Block& block : blocks) {
    const size_t span = static_cast<size_t>(std::clamp(block.span, 1, static_cast<int>(bottoms.size())));
    Place place;
    place.span = static_cast<int>(span);
    const bool fixed = block.column >= 0;
    const size_t first = fixed ? std::min(static_cast<size_t>(block.column), bottoms.size() - span) : 0;
    const size_t last = fixed ? first : bottoms.size() - span;
    for (size_t column = first; column <= last; ++column) {
      const float top = *std::max_element(bottoms.begin() + static_cast<std::ptrdiff_t>(column), bottoms.begin() + static_cast<std::ptrdiff_t>(column + span));
      if (column == first || top < place.top) {
        place.column = static_cast<int>(column);
        place.top = top;
      }
    }
    for (size_t column = 0; column < span; ++column)
      bottoms[static_cast<size_t>(place.column) + column] = place.top + block.height + gap;
    height = std::max(height, place.top + block.height);
    places.push_back(place);
  }
  return height;
}

// --- video -------------------------------------------------------------------

void chooseQuality(contract::VideoSettings& video, const std::string& preset, Size display)
{
  const int megabits = video.preset == "low" ? 4 : video.preset == "high" ? 16 : 8;
  video.preset = preset;
  video.custom = preset == "custom";
  if (!video.custom)
    return;
  // Custom starts from what the preset recorded.
  if (video.bitrateKbps <= 0)
    video.bitrateKbps = megabits * 1000;
  if (video.width < 320)
    video.width = display.width > 0 ? display.width : 1920;
  if (video.height < 240)
    video.height = display.height > 0 ? display.height : 1080;
}

// --- audio -------------------------------------------------------------------

std::string sourceLabel(const std::string& kind)
{
  return kind == "input" ? "Microphone" : kind == "process" ? "App audio" : "Desktop audio";
}

std::string sourceApp(const contract::AudioSourceConfig& source)
{
  const std::string window = source.window.value_or("");
  return services::lowerText(window.substr(std::min(window.find_first_not_of(": "), window.size())));
}

std::string normalizeApp(const std::string& typed, bool windows)
{
  const size_t first = typed.find_first_not_of(" \t\"");
  if (first == std::string::npos)
    return {};
  std::string app = services::lowerText(typed.substr(first, typed.find_last_not_of(" \t\"") - first + 1));
  app = services::fileName(app);
  if (windows && !app.empty() && !app.ends_with(".exe"))
    app += ".exe";
  return app;
}

void setSourceApp(contract::AudioSourceConfig& source, const std::string& typed, bool windows)
{
  const std::string app = normalizeApp(typed, windows);
  source.window = "::" + app;
  source.name = app.empty() ? "App audio" : "App: " + app;
}

namespace {

bool taken(const std::vector<contract::AudioSourceConfig>& sources, const std::string& kind, const std::string& id)
{
  return std::any_of(sources.begin(), sources.end(), [&](const auto& source) { return source.kind == kind && source.id == id; });
}

} // namespace

std::vector<Choice> deviceChoices(const std::vector<contract::AudioSourceConfig>& sources, size_t index,
                                  const std::vector<contract::AudioDeviceInfo>& devices)
{
  std::vector<Choice> choices;
  const contract::AudioSourceConfig& source = sources[index];
  bool found = false;
  for (const auto& device : devices) {
    if (device.isInput != (source.kind == "input") || (device.id != source.id && taken(sources, source.kind, device.id)))
      continue;
    found = found || device.id == source.id;
    choices.push_back({device.id, device.name});
  }
  if (!found)
    choices.insert(choices.begin(), {source.id, (source.name.empty() ? "Saved device" : source.name) + (devices.empty() ? "" : " (unavailable)")});
  return choices;
}

std::optional<contract::AudioSourceConfig> newSource(const std::vector<contract::AudioSourceConfig>& sources, const std::string& kind,
                                                     const std::vector<contract::AudioDeviceInfo>& devices)
{
  contract::AudioSourceConfig source;
  source.kind = kind;
  if (kind == "process") {
    source.name = "App audio";
    source.window = "::";
    source.excludeFromDesktop = true;
    return source;
  }
  for (const auto& device : devices)
    if (device.isInput == (kind == "input") && !taken(sources, kind, device.id)) {
      source.id = device.id;
      source.name = device.name;
      return source;
    }
  return std::nullopt;
}

// --- shortcuts ---------------------------------------------------------------

contract::HotkeyEntry newShortcut()
{
  static std::mt19937_64 random{std::random_device{}()};
  char id[64];
  std::snprintf(id, sizeof id, "hotkey_%016llx%016llx", static_cast<unsigned long long>(random()), static_cast<unsigned long long>(random()));
  contract::HotkeyEntry entry;
  entry.id = id;
  entry.label = "New shortcut";
  entry.action = "save_clip";
  entry.durationSec = 60;
  entry.durationUnit = "sec";
  return entry;
}

double clipSeconds(const contract::HotkeyEntry& hotkey)
{
  return hotkey.durationSec && *hotkey.durationSec > 0 ? *hotkey.durationSec : 60;
}

void setClipSeconds(contract::HotkeyEntry& hotkey, double seconds)
{
  hotkey.durationSec = std::max(1.0, std::round(seconds));
}

unsigned windowsKey(int rmlKey)
{
  using namespace Rml::Input;
  const auto from = [&](int first, int last, unsigned code) { return rmlKey >= first && rmlKey <= last ? code + static_cast<unsigned>(rmlKey - first) : 0u; };
  if (const unsigned code = from(KI_0, KI_9, 0x30))
    return code;
  if (const unsigned code = from(KI_A, KI_Z, 0x41))
    return code;
  if (const unsigned code = from(KI_NUMPAD0, KI_NUMPAD9, 0x60))
    return code;
  if (const unsigned code = from(KI_F1, KI_F24, 0x70))
    return code;
  switch (rmlKey) {
  case KI_SPACE: return 0x20;
  case KI_BACK: return 0x08;
  case KI_TAB: return 0x09;
  case KI_RETURN:
  case KI_NUMPADENTER: return 0x0d;
  case KI_PAUSE: return 0x13;
  case KI_CAPITAL: return 0x14;
  case KI_ESCAPE: return 0x1b;
  case KI_PRIOR: return 0x21;
  case KI_NEXT: return 0x22;
  case KI_END: return 0x23;
  case KI_HOME: return 0x24;
  case KI_LEFT: return 0x25;
  case KI_UP: return 0x26;
  case KI_RIGHT: return 0x27;
  case KI_DOWN: return 0x28;
  case KI_SNAPSHOT: return 0x2c;
  case KI_INSERT: return 0x2d;
  case KI_DELETE: return 0x2e;
  case KI_LWIN: return 0x5b;
  case KI_RWIN: return 0x5c;
  case KI_MULTIPLY: return 0x6a;
  case KI_ADD: return 0x6b;
  case KI_SUBTRACT: return 0x6d;
  case KI_DECIMAL: return 0x6e;
  case KI_DIVIDE: return 0x6f;
  case KI_NUMLOCK: return 0x90;
  case KI_SCROLL: return 0x91;
  case KI_LSHIFT: return 0xa0;
  case KI_RSHIFT: return 0xa1;
  case KI_LCONTROL: return 0xa2;
  case KI_RCONTROL: return 0xa3;
  case KI_LMENU: return 0xa4;
  case KI_RMENU: return 0xa5;
  case KI_OEM_1: return 0xba;
  case KI_OEM_PLUS: return 0xbb;
  case KI_OEM_COMMA: return 0xbc;
  case KI_OEM_MINUS: return 0xbd;
  case KI_OEM_PERIOD: return 0xbe;
  case KI_OEM_2: return 0xbf;
  case KI_OEM_3: return 0xc0;
  case KI_OEM_4: return 0xdb;
  case KI_OEM_5: return 0xdc;
  case KI_OEM_6: return 0xdd;
  case KI_OEM_7: return 0xde;
  case KI_OEM_102: return 0xe2;
  default: return 0;
  }
}

// --- storage -----------------------------------------------------------------

std::string removal(const policy::StorageStatus& status)
{
  const std::string size = " (" + bytesShort(status.reclaimBytes) + ")";
  return status.reclaimCount == 1 ? "oldest clip" + size : std::to_string(status.reclaimCount) + " oldest clips" + size;
}

std::string storageNotice(const policy::StorageStatus& status, bool draft)
{
  if (status.reason == "cleaning")
    return draft ? "Saving deletes the " + removal(status) + "." : "Deleting the " + removal(status) + ".";
  if (status.reason == "needs-review")
    return draft ? "Getting under this limit deletes the " + removal(status) + ". Shard asks first."
                 : "Cleanup is paused. Getting under the limit deletes the " + removal(status) + ".";
  if (status.reason == "recent")
    return "Over the limit. Clips are kept for at least a day.";
  if (status.reason == "minimum")
    return "Over the limit. The " + std::to_string(policy::kMinRetainedClips) + " newest clips are always kept.";
  if (status.reason == "busy")
    return "Over the limit. Some clips are in use, so Shard tries again shortly.";
  return {};
}

bool storageRulesDiffer(const contract::StorageSettings& a, const contract::StorageSettings& b)
{
  return a.autoCleanup != b.autoCleanup || a.limitGb != b.limitGb || a.deleteEdited != b.deleteEdited;
}

} // namespace shard::ui::app::settings
