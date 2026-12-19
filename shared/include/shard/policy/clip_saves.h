// Clip save requests between acceptance and their terminal core event.
// Ported from app/src/shared/clip-saves.ts.
#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <deque>
#include <set>

namespace shard::policy {

class ClipSaveTracker {
public:
  size_t size() const { return pending_.size(); }

  void queued(const nlohmann::json& request);
  void settled(const nlohmann::json& request);
  // A (re)started core has no queued saves and numbers requests from 1 again.
  void clear();

  // Applies a core event; true when it concerned clip saves.
  bool apply(const std::string& type, const nlohmann::json& params);

private:
  std::set<uint64_t> pending_;
  // Recently finished ids: a fast save's result can arrive before the
  // clip.save reply that also reports its id.
  std::deque<uint64_t> finished_;
};

} // namespace shard::policy
