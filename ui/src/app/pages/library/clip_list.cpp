#include "app/pages/library/clip_list.h"

#include "services/text.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <ctime>

namespace shard::ui::app {

namespace {

struct OrderNames {
  ClipOrder order;
  const char* id;
  const char* label; // only for those that are not in the menu
};
constexpr OrderNames kOrders[] = {
    {ClipOrder::Newest, "newest", ""},
    {ClipOrder::Oldest, "oldest", ""},
    {ClipOrder::Longest, "longest", ""},
    {ClipOrder::Largest, "largest", ""},
    {ClipOrder::Favorites, "favorites", ""},
    {ClipOrder::Game, "game", ""},
    {ClipOrder::Name, "name", ""},
    {ClipOrder::Shortest, "shortest", "Shortest"},
    {ClipOrder::Smallest, "smallest", "Smallest"},
    {ClipOrder::GameReversed, "game-reversed", "Game, Z to A"},
    {ClipOrder::NameReversed, "name-reversed", "Name, Z to A"},
    {ClipOrder::Type, "type", "Type"},
    {ClipOrder::TypeReversed, "type-reversed", "Type, Z to A"},
};

struct Column {
  const char* id;
  ClipOrder first, second;
};
constexpr Column kColumns[] = {
    {"name", ClipOrder::Name, ClipOrder::NameReversed},   {"type", ClipOrder::Type, ClipOrder::TypeReversed},
    {"game", ClipOrder::Game, ClipOrder::GameReversed},   {"date", ClipOrder::Newest, ClipOrder::Oldest},
    {"length", ClipOrder::Longest, ClipOrder::Shortest}, {"size", ClipOrder::Largest, ClipOrder::Smallest},
};

void setSort(services::ClipQuery& query, ClipOrder order)
{
  using services::ClipSort;
  query.sort = ClipSort::Newest;
  query.reversed = false;
  switch (order) {
  case ClipOrder::Oldest: query.sort = ClipSort::Oldest; break;
  case ClipOrder::Favorites: query.sort = ClipSort::Favorites; break;
  case ClipOrder::Shortest: query.reversed = true; [[fallthrough]];
  case ClipOrder::Longest: query.sort = ClipSort::Longest; break;
  case ClipOrder::Smallest: query.reversed = true; [[fallthrough]];
  case ClipOrder::Largest: query.sort = ClipSort::Largest; break;
  case ClipOrder::GameReversed: query.reversed = true; [[fallthrough]];
  case ClipOrder::Game: query.sort = ClipSort::Game; break;
  default: break; // newest; by name and by type are sorted here
  }
}

// The plural of what stands in the column: "Clip", "Edit" or "Recording".
const char* typeHeading(const contract::ClipRecord& clip)
{
  return clip.source == "recording" ? "Recordings" : clip.source == "edited" ? "Edits" : "Clips";
}

const char* weekday(double ms)
{
  static constexpr const char* kNames[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  const auto seconds = static_cast<std::time_t>(ms / 1000);
  std::tm local{};
#ifdef _WIN32
  localtime_s(&local, &seconds);
#else
  localtime_r(&seconds, &local);
#endif
  return kNames[std::clamp(local.tm_wday, 0, 6)];
}

bool digit(char c) { return c >= '0' && c <= '9'; }

} // namespace

const char* orderId(ClipOrder order)
{
  for (const OrderNames& names : kOrders)
    if (names.order == order)
      return names.id;
  return "newest";
}

const char* orderLabel(ClipOrder order)
{
  for (const OrderNames& names : kOrders)
    if (names.order == order)
      return names.label;
  return "";
}

ClipOrder orderOfColumn(const std::string& column, ClipOrder current)
{
  for (const Column& c : kColumns)
    if (column == c.id)
      return current == c.first ? c.second : c.first;
  return current;
}

ClipOrder orderFromId(const std::string& id)
{
  for (const OrderNames& names : kOrders)
    if (id == names.id)
      return names.order;
  return ClipOrder::Newest;
}

bool hasAutomaticName(const std::string& stem)
{
  std::string name = services::lowerText(stem);
  if (const size_t edited = name.find("-edited"); edited != std::string::npos)
    name.resize(edited);
  if (name.starts_with("medaltv")) // MedalTVGameName20261217124108123
    return name.size() > 7 + 17 && std::all_of(name.end() - 17, name.end(), digit);
  for (const std::string prefix : {"clip", "recording"})
    if (name.starts_with(prefix)) {
      const std::string rest = name.substr(prefix.size());
      const auto digits = std::count_if(rest.begin(), rest.end(), digit);
      return digits >= 14 && std::all_of(rest.begin(), rest.end(), [](char c) { return digit(c) || c == '-' || c == '_'; });
    }
  return false;
}

// --- the list ----------------------------------------------------------------

bool ClipList::build(const std::vector<contract::ClipRecord>& clips, const services::ClipQuery& query, ClipOrder order, double now)
{
  services::ClipQuery wanted = query;
  setSort(wanted, order);
  std::vector<size_t> matches = services::queryClips(clips, wanted, [this](double ms) { return dateTime(ms); });
  const bool byName = order == ClipOrder::Name || order == ClipOrder::NameReversed;
  if (byName || order == ClipOrder::Type || order == ClipOrder::TypeReversed) {
    const bool reversed = order == ClipOrder::NameReversed || order == ClipOrder::TypeReversed;
    std::vector<std::string> keys(clips.size());
    for (const size_t i : matches)
      keys[i] = byName ? services::lowerText(stem(clips[i])) : typeHeading(clips[i]);
    std::stable_sort(matches.begin(), matches.end(), [&](size_t a, size_t b) { return reversed ? keys[b] < keys[a] : keys[a] < keys[b]; });
  }

  std::vector<contract::ClipRecord> listed;
  listed.reserve(matches.size());
  bytes_ = 0;
  for (const size_t i : matches) {
    listed.push_back(clips[i]);
    bytes_ += clips[i].sizeBytes;
  }
  bool changed = order != order_ || listed.size() != clips_.size() ||
                 !std::equal(listed.begin(), listed.end(), clips_.begin(), [](const auto& a, const auto& b) { return a.id == b.id; });
  clips_ = std::move(listed);
  order_ = order;

  nameDays(now);
  std::vector<Section> sections;
  for (const contract::ClipRecord& clip : clips_) {
    std::string text = heading(clip);
    if (sections.empty() || sections.back().heading != text)
      sections.push_back({std::move(text), 0});
    ++sections.back().count;
  }
  changed = changed || !std::equal(sections.begin(), sections.end(), sections_.begin(), sections_.end(),
                                   [](const Section& a, const Section& b) { return a.heading == b.heading && a.count == b.count; });
  sections_ = std::move(sections);
  return changed;
}

size_t ClipList::indexOf(const std::string& id) const
{
  return static_cast<size_t>(std::find_if(clips_.begin(), clips_.end(), [&](const auto& clip) { return clip.id == id; }) - clips_.begin());
}

// --- headings ----------------------------------------------------------------

// The system formats dates in the user's time zone and language, so a day is
// whatever has the same date. Walking back in steps of an hour meets every day
// of the last week, also when the clocks change.
void ClipList::nameDays(double now)
{
  const std::string today = date(now);
  if (today == today_)
    return;
  today_ = today;
  recentDays_.clear();
  std::string day;
  double end = now;
  size_t ago = 0;
  constexpr double kHour = 3'600'000;
  for (double t = now; ago < 7 && t > now - 9 * 24 * kHour; t -= kHour) {
    const std::string text = date(t);
    if (text == day)
      continue;
    if (!day.empty()) {
      // The middle of a day is far from any clock change.
      recentDays_.emplace(day, ago == 0 ? "Today" : ago == 1 ? "Yesterday" : weekday((end + t) / 2));
      ++ago;
    }
    day = text;
    end = t;
  }
}

std::string ClipList::heading(const contract::ClipRecord& clip) const
{
  switch (order_) {
  case ClipOrder::Longest: return "Longest first";
  case ClipOrder::Shortest: return "Shortest first";
  case ClipOrder::Largest: return "Largest first";
  case ClipOrder::Smallest: return "Smallest first";
  case ClipOrder::Favorites: return clip.protectedClip ? "Favorites" : "Other clips";
  case ClipOrder::Game:
  case ClipOrder::GameReversed: return services::clipDisplayName(clip);
  case ClipOrder::Name: return "By name";
  case ClipOrder::NameReversed: return "By name, Z to A";
  case ClipOrder::Type:
  case ClipOrder::TypeReversed: return typeHeading(clip);
  default: break;
  }
  const std::string day = date(clip.createdAt);
  const auto it = recentDays_.find(day);
  return it != recentDays_.end() ? it->second : day;
}

// --- texts -------------------------------------------------------------------

std::string ClipList::dateTime(double ms) const
{
  if (dates_.size() > 20000)
    dates_.clear();
  std::string& text = dates_[static_cast<int64_t>(ms)];
  if (text.empty())
    text = system_.formatDate(ms, services::DateStyle::DateTime);
  return text;
}

std::string ClipList::date(double ms) const
{
  const std::string text = dateTime(ms);
  return text.substr(0, text.rfind(", "));
}

std::string ClipList::time(double ms) const
{
  const std::string text = dateTime(ms);
  const size_t at = text.rfind(", ");
  return at == std::string::npos ? text : text.substr(at + 2);
}

std::string ClipList::stem(const contract::ClipRecord& clip)
{
  return services::fromPath(services::toPath(clip.path).stem());
}

std::string ClipList::title(const contract::ClipRecord& clip) const
{
  return titleIsGame(clip) ? services::clipDisplayName(clip) : stem(clip);
}

std::string ClipList::detail(const contract::ClipRecord& clip) const
{
  return titleIsGame(clip) ? services::formatClipSize(clip.sizeBytes) : services::clipDisplayName(clip);
}

std::string ClipList::moment(const contract::ClipRecord& clip) const
{
  return byDate(order_) ? time(clip.createdAt) : system_.formatDate(clip.createdAt, services::DateStyle::ShortDate);
}

} // namespace shard::ui::app
