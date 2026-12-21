// What the Settings page does that has nothing to do with elements: the draft
// with unsaved changes, what a click on a quality or an audio source changes,
// search, the column layout, and the sentences about storage.
#pragma once

#include "shard/contract/rpc.h"
#include "shard/contract/settings.h"
#include "shard/policy/storage_policy.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::app::settings {

struct Section {
  const char* id; // data-shard-section, the `section` parameter of the page
  const char* label;
  const char* icon;
};
const std::vector<Section>& sections();
// `id`, or the first section when there is none of that name.
std::string sectionOr(const std::string& id, const std::string& fallback = "appearance");

// --- unsaved changes ---------------------------------------------------------

bool same(const contract::Settings& a, const contract::Settings& b);

// What the page edits. Every change goes through the replay policy, so the
// buffer length and its memory move together as they will when saved.
class Draft {
public:
  explicit Draft(contract::Settings saved) : saved_(saved), value_(std::move(saved)) {}

  const contract::Settings& saved() const { return saved_; }
  const contract::Settings& value() const { return value_; }
  bool dirty() const { return dirty_; }

  void edit(const std::function<void(contract::Settings&)>& change);
  void discard();
  // The settings were saved, here or elsewhere. Fields the user did not touch
  // follow, unsaved changes stay.
  void savedElsewhere(const contract::Settings& next);
  // A save of `request` ended with `stored`, which can differ from it.
  void savedAs(const contract::Settings& request, const contract::Settings& stored);

private:
  contract::Settings saved_, value_;
  bool dirty_ = false;
};

// `draft` with everything that is as in `before` taken from `after`.
contract::Settings rebase(const contract::Settings& draft, const contract::Settings& before, const contract::Settings& after);

// --- search ------------------------------------------------------------------

// Every word of `query` occurs in `text`, in any case.
bool matches(const std::string& query, const std::string& text);

// --- columns -----------------------------------------------------------------

// How many columns of groups fit into a width in dp: one, or two side by side.
// A third left most sections with a short row and a hole, so a wide window
// centres two columns instead (settings.rcss).
int columnsFor(float width);

struct Block {
  int span = 1;
  float height = 0;
  int column = -1; // to stay in, -1: wherever it fits
};
struct Place {
  int column = 0;
  int span = 1;
  float top = 0;
};
// Puts each block where it starts highest, left before right, so that reading
// across the rows follows the order. Returns the height of it all.
// A block with a column only finds its place in there.
float flow(const std::vector<Block>& blocks, int columns, float gap, std::vector<Place>& places);

// --- video -------------------------------------------------------------------

struct Size {
  int width = 0, height = 0;
};
void chooseQuality(contract::VideoSettings& video, const std::string& preset, Size display);

// --- audio -------------------------------------------------------------------

struct Choice {
  std::string value, label;
};

std::string sourceLabel(const std::string& kind); // "Desktop audio"
// The program of an app source, without the "::" it is stored with.
std::string sourceApp(const contract::AudioSourceConfig& source);
std::string normalizeApp(const std::string& typed, bool windows);
void setSourceApp(contract::AudioSourceConfig& source, const std::string& typed, bool windows);
// The devices a source can switch to: its own and the ones no other source of
// its kind has. A saved device that is not there is listed as unavailable.
std::vector<Choice> deviceChoices(const std::vector<contract::AudioSourceConfig>& sources, size_t index,
                                  const std::vector<contract::AudioDeviceInfo>& devices);
// A new source of this kind, or nothing while every device is in use.
std::optional<contract::AudioSourceConfig> newSource(const std::vector<contract::AudioSourceConfig>& sources, const std::string& kind,
                                                     const std::vector<contract::AudioDeviceInfo>& devices);

// --- shortcuts ---------------------------------------------------------------

contract::HotkeyEntry newShortcut();
double clipSeconds(const contract::HotkeyEntry& hotkey);
void setClipSeconds(contract::HotkeyEntry& hotkey, double seconds);
// RmlUi's key for a Windows virtual-key code, 0 for keys nobody assigns.
unsigned windowsKey(int rmlKey);

template <class T> void moveItem(std::vector<T>& items, size_t from, int by)
{
  const size_t to = from + static_cast<size_t>(by);
  if (from < items.size() && to < items.size())
    std::swap(items[from], items[to]);
}

// --- storage -----------------------------------------------------------------

// "oldest clip (1.2 GB)", "12 oldest clips (4.3 GB)"
std::string removal(const policy::StorageStatus& status);
// What to say about a limit that is exceeded; empty while there is nothing.
std::string storageNotice(const policy::StorageStatus& status, bool draft);
bool storageRulesDiffer(const contract::StorageSettings& a, const contract::StorageSettings& b);

} // namespace shard::ui::app::settings
