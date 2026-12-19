#include "capture/linux/portal_protocol.h"

#include "platform/linux/text_file.h"

#include <algorithm>
#include <fstream>
#include <iterator>

namespace shard::capture {

std::string portalRequestPath(const std::string& uniqueName, const std::string& token)
{
  std::string sender = uniqueName.starts_with(':') ? uniqueName.substr(1) : uniqueName;
  std::replace(sender.begin(), sender.end(), '.', '_');
  return "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
}

PortalAnswer portalAnswer(uint32_t response)
{
  return response == 0 ? PortalAnswer::Granted : response == 1 ? PortalAnswer::Cancelled : PortalAnswer::Failed;
}

uint32_t portalCursorMode(uint32_t version, uint32_t availableModes)
{
  constexpr uint32_t kHidden = 1, kEmbedded = 2;
  if (version < 2)
    return 0;
  if (availableModes & kEmbedded)
    return kEmbedded;
  return availableModes & kHidden ? kHidden : 0;
}

std::optional<std::string> portalSessionHandle(const nlohmann::json& results)
{
  const auto handle = results.find("session_handle");
  if (handle == results.end() || !handle->is_string() || !handle->get_ref<const std::string&>().starts_with('/'))
    return std::nullopt;
  return handle->get<std::string>();
}

std::optional<PortalStream> portalStream(const nlohmann::json& results)
{
  if (!results.is_object())
    return std::nullopt;
  const auto streams = results.find("streams");
  if (streams == results.end() || !streams->is_array() || streams->empty())
    return std::nullopt;
  const auto& first = streams->front();
  if (!first.is_array() || first.empty() || !first[0].is_number_unsigned())
    return std::nullopt;
  PortalStream stream;
  stream.nodeId = first[0].get<uint32_t>();
  if (first.size() > 1 && first[1].is_object())
    if (const auto serial = first[1].find("pipewire-serial"); serial != first[1].end() && serial->is_number_unsigned())
      stream.serial = serial->get<uint64_t>();
  if (const auto token = results.find("restore_token"); token != results.end() && token->is_string())
    stream.restoreToken = token->get<std::string>();
  return stream;
}

std::string loadRestoreToken(const std::filesystem::path& file, int monitor)
{
  std::ifstream in(file, std::ios::binary);
  if (!in)
    return {};
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const auto json = nlohmann::json::parse(text, nullptr, false);
  if (!json.is_object())
    return {};
  const auto savedMonitor = json.find("monitor");
  const auto token = json.find("restoreToken");
  if (savedMonitor == json.end() || !savedMonitor->is_number_integer() || savedMonitor->get<int>() != monitor ||
      token == json.end() || !token->is_string())
    return {};
  return token->get<std::string>();
}

bool saveRestoreToken(const std::filesystem::path& file, int monitor, const std::string& token)
{
  return platform::writeFileIfChanged(file, nlohmann::json{{"restoreToken", token}, {"monitor", monitor}}.dump(2) + "\n");
}

} // namespace shard::capture
