// What the library lists: the matching clips in order, their days and the texts
// on their cards. No elements in here.
#pragma once

#include "services/app_services.h"
#include "services/library_query.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace shard::ui::app {

// The orders of the library. The first seven are in the menu; the others are
// reached by a click on a column of the list, which keeps the menu short.
enum class ClipOrder { Newest, Oldest, Longest, Largest, Favorites, Game, Name, Shortest, Smallest, GameReversed, NameReversed, Type, TypeReversed };
const char* orderId(ClipOrder order); // as it is remembered and in the menu
ClipOrder orderFromId(const std::string& id);
// What the closed menu shows for an order it does not have. Empty for the others.
const char* orderLabel(ClipOrder order);
// After a click on "name", "type", "game", "date", "length" or "size": the
// order people expect of that column first, then the other way round.
ClipOrder orderOfColumn(const std::string& column, ClipOrder current);
inline bool byDate(ClipOrder order) { return order == ClipOrder::Newest || order == ClipOrder::Oldest; }

// Whether a file still has the name Shard or Medal gave it: "clip-20261217-...",
// also after an export ("-edited").
bool hasAutomaticName(const std::string& stem);

class ClipList {
public:
  // Clips under one heading: a day, a game, or everything in other orders.
  struct Section {
    std::string heading;
    size_t count = 0;
  };

  explicit ClipList(services::SystemService& system) : system_(system) {}

  // Keeps copies, so the list stays valid while the library changes. True when
  // other clips are listed now, or in another order.
  bool build(const std::vector<contract::ClipRecord>& clips, const services::ClipQuery& query, ClipOrder order, double now);

  size_t size() const { return clips_.size(); }
  const contract::ClipRecord& operator[](size_t index) const { return clips_[index]; }
  size_t indexOf(const std::string& id) const; // size() when it is not listed
  const std::vector<Section>& sections() const { return sections_; }
  double bytes() const { return bytes_; }

  // The name the user gave the file, otherwise the game.
  std::string title(const contract::ClipRecord& clip) const;
  // Under the title: the game, or the size when the title is the game already,
  // and when. Days have headings, so then the time is enough.
  bool titleIsGame(const contract::ClipRecord& clip) const { return hasAutomaticName(stem(clip)); }
  std::string detail(const contract::ClipRecord& clip) const;
  std::string moment(const contract::ClipRecord& clip) const;
  static std::string stem(const contract::ClipRecord& clip);

  std::string dateTime(double ms) const; // "17 Dec 2026, 12:41"
  std::string date(double ms) const;     // "17 Dec 2026"
  std::string time(double ms) const;     // "12:41"

private:
  void nameDays(double now);
  std::string heading(const contract::ClipRecord& clip) const;

  services::SystemService& system_;
  std::vector<contract::ClipRecord> clips_;
  std::vector<Section> sections_;
  ClipOrder order_ = ClipOrder::Newest;
  double bytes_ = 0;
  std::string today_;
  std::unordered_map<std::string, std::string> recentDays_; // date to "Today", "Monday"
  mutable std::unordered_map<int64_t, std::string> dates_;  // asking the system is slow for thousands of clips
};

} // namespace shard::ui::app
