#include "shard/policy/clip_saves.h"

#include <algorithm>
#include <cmath>

namespace shard::policy {

namespace {

constexpr size_t kRecentFinished = 64;

std::optional<uint64_t> requestId(const nlohmann::json& request)
{
  if (!request.is_number())
    return std::nullopt;
  if (request.is_number_unsigned())
    return request.get<uint64_t>();
  if (request.is_number_integer()) {
    const auto value = request.get<int64_t>();
    return value >= 0 ? std::optional<uint64_t>(static_cast<uint64_t>(value)) : std::nullopt;
  }
  const double value = request.get<double>();
  if (!std::isfinite(value) || value < 0 || value != std::floor(value) || value > 9e15)
    return std::nullopt;
  return static_cast<uint64_t>(value);
}

} // namespace

void ClipSaveTracker::queued(const nlohmann::json& request)
{
  const auto id = requestId(request);
  if (!id)
    return;
  if (std::find(finished_.begin(), finished_.end(), *id) != finished_.end())
    return;
  pending_.insert(*id);
}

void ClipSaveTracker::settled(const nlohmann::json& request)
{
  const auto id = requestId(request);
  if (!id)
    return;
  pending_.erase(*id);
  finished_.push_back(*id);
  if (finished_.size() > kRecentFinished)
    finished_.pop_front();
}

void ClipSaveTracker::clear()
{
  pending_.clear();
  finished_.clear();
}

bool ClipSaveTracker::apply(const std::string& type, const nlohmann::json& params)
{
  if (type == "ready") {
    clear();
    return true;
  }
  if (type == "clip.queued") {
    queued(params.is_object() && params.contains("request") ? params["request"] : nlohmann::json());
    return true;
  }
  if (type == "clip.saved" || type == "clip.dropped") {
    settled(params.is_object() && params.contains("request") ? params["request"] : nlohmann::json());
    return true;
  }
  if (type == "error") {
    if (!params.is_object() || !params.contains("request") || params["request"].is_null())
      return false;
    settled(params["request"]);
    return true;
  }
  return false;
}

} // namespace shard::policy
