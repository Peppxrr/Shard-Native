#include "shard/contract/events.h"

namespace shard::contract {

nlohmann::json clipQueuedParams(uint64_t request, int requestedSec, size_t depth)
{
  return {{"request", request}, {"requestedSec", requestedSec}, {"depth", depth}};
}

nlohmann::json clipSettledParams(uint64_t request)
{
  return {{"request", request}};
}

nlohmann::json hotkeyPressedParams(const std::string& id)
{
  return {{"id", id}};
}

nlohmann::json gameChangedParams(const std::string& exe, const std::optional<std::string>& name, int pid, bool known,
                                 std::optional<bool> elevated)
{
  return {{"exe", exe},
          {"name", name ? nlohmann::json(*name) : nlohmann::json(nullptr)},
          {"pid", pid},
          {"known", known},
          {"elevated", elevated ? nlohmann::json(*elevated) : nlohmann::json(nullptr)}};
}

nlohmann::json ringStatsParams(double secondsBuffered, double mbUsed)
{
  return {{"secondsBuffered", secondsBuffered}, {"mbUsed", mbUsed}};
}

nlohmann::json captureMethodParams(const std::string& method, const std::string& reason)
{
  return {{"method", method}, {"reason", reason}};
}

nlohmann::json errorParams(const std::string& code, const std::string& message, std::optional<uint64_t> request)
{
  nlohmann::json j = {{"code", code}, {"message", message}};
  if (request)
    j["request"] = *request;
  return j;
}

nlohmann::json recordingStateParams(bool active, const std::string& path)
{
  return {{"active", active}, {"path", path}};
}

} // namespace shard::contract
