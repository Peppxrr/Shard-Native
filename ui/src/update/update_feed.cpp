#include "update_feed.h"

#include "update_storage.h"
#include "version.h"

#include <algorithm>
#include <cctype>
#include <string_view>

namespace shard::update {

namespace {

constexpr uint64_t kMaxPackage = uint64_t(1) << 30;

bool isLocalAddress(std::string_view url)
{
  constexpr std::string_view scheme = "http://";
  if (!url.starts_with(scheme))
    return false;
  std::string_view host = url.substr(scheme.size());
  host = host.substr(0, host.find_first_of("/?#"));
  if (host.find('@') != std::string_view::npos)
    return false;
  if (const size_t port = host.rfind(':'); port != std::string_view::npos && host.back() != ']') {
    const std::string_view digits = host.substr(port + 1);
    if (digits.empty() || !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c); }))
      return false;
    host = host.substr(0, port);
  }
  return host == "127.0.0.1" || host == "localhost" || host == "[::1]";
}

} // namespace

UpdateFeed releaseFeed()
{
  UpdateFeed feed;
  feed.feedBase = "https://github.com/Peppxrr/Shard-Native/releases/latest/download/";
  feed.packageBase = "https://github.com/Peppxrr/Shard-Native/releases/download/v{version}/";
  return feed;
}

std::optional<std::string> developerFeedArgument(const std::vector<std::string>& arguments)
{
  constexpr std::string_view flag = "--update-feed";
  for (size_t i = 0; i < arguments.size(); ++i) {
    const std::string_view argument = arguments[i];
    if (argument == flag && i + 1 < arguments.size())
      return arguments[i + 1];
    if (argument.starts_with(flag) && argument.size() > flag.size() && argument[flag.size()] == '=')
      return std::string(argument.substr(flag.size() + 1));
  }
  return std::nullopt;
}

std::optional<UpdateFeed> developerFeed(const std::string& value,
                                        const std::function<bool(const std::filesystem::path&)>& remote)
{
  UpdateFeed feed;
  feed.allowPrerelease = true;
  if (isLocalAddress(value)) {
    feed.feedBase = value.back() == '/' ? value : value + "/";
    feed.packageBase = feed.feedBase;
    return feed;
  }
  const std::filesystem::path folder(std::u8string(value.begin(), value.end()));
  std::error_code error;
  // Two leading separators are a network share, which is not this computer.
  const bool share = value.starts_with("\\\\") || value.starts_with("//");
  if (share || !folder.is_absolute() || remote(folder) || !std::filesystem::is_directory(folder, error))
    return std::nullopt;
  feed.folder = folder;
  return feed;
}

std::string packageUrl(const UpdateFeed& feed, const std::string& version, const std::string& fileName)
{
  constexpr std::string_view placeholder = "{version}";
  std::string url = feed.packageBase;
  if (const size_t at = url.find(placeholder); at != std::string::npos)
    url.replace(at, placeholder.size(), version);
  return url + fileName;
}

std::string packageProblem(const PackageEntry& entry, const std::string& appId)
{
  if (entry.packageId != appId)
    return "it belongs to another application";
  if (!isValidVersion(entry.version))
    return "its version is not valid";
  if (!isPackageFileName(entry.fileName))
    return "its file name is not valid";
  const bool hash = entry.sha256.size() == 64 && std::all_of(entry.sha256.begin(), entry.sha256.end(),
                                                             [](unsigned char c) { return std::isxdigit(c); });
  if (!hash)
    return "it has no SHA-256";
  if (entry.size == 0 || entry.size > kMaxPackage)
    return "its size is not plausible";
  return {};
}

} // namespace shard::update
