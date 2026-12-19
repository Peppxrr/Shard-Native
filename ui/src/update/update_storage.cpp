#include "update_storage.h"

#include "sha256.h"
#include "version.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace shard::update {

namespace fs = std::filesystem;

namespace {

bool isHash(const std::string& text)
{
  return text.size() == 64 &&
         std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string textOf(const nlohmann::json& data, const char* key)
{
  const auto it = data.find(key);
  return it != data.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::optional<std::string> versionOf(const nlohmann::json& data, const char* key)
{
  std::string text = textOf(data, key);
  return isValidVersion(text) ? std::optional(std::move(text)) : std::nullopt;
}

nlohmann::json toJson(const UpdatePreferences& value)
{
  nlohmann::json data = nlohmann::json::object();
  if (value.dismissedVersion)
    data["dismissedVersion"] = *value.dismissedVersion;
  if (value.scheduledVersion)
    data["scheduledVersion"] = *value.scheduledVersion;
  if (value.attemptedVersion)
    data["attemptedVersion"] = *value.attemptedVersion;
  if (value.downloaded)
    data["downloaded"] = {{"version", value.downloaded->version},
                          {"fileName", value.downloaded->fileName},
                          {"sha256", value.downloaded->sha256}};
  return data;
}

} // namespace

bool isPackageFileName(const std::string& name)
{
  constexpr std::string_view extension = ".nupkg";
  return name.size() > extension.size() && name.size() <= 200 && name.ends_with(extension) && name.front() != '.' &&
         name.find("..") == std::string::npos && std::all_of(name.begin(), name.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-' ||
                  c == '_';
         });
}

UpdatePreferencesFile::UpdatePreferencesFile(fs::path file) : file_(std::move(file))
{
  std::ifstream in(file_, std::ios::binary);
  if (!in)
    return;
  const auto data = nlohmann::json::parse(in, nullptr, false);
  if (!data.is_object())
    return;
  value_.dismissedVersion = versionOf(data, "dismissedVersion");
  value_.scheduledVersion = versionOf(data, "scheduledVersion");
  value_.attemptedVersion = versionOf(data, "attemptedVersion");
  if (const auto it = data.find("downloaded"); it != data.end() && it->is_object()) {
    DownloadedPackage package{textOf(*it, "version"), textOf(*it, "fileName"), textOf(*it, "sha256")};
    if (isValidVersion(package.version) && isPackageFileName(package.fileName) && isHash(package.sha256))
      value_.downloaded = std::move(package);
  }
}

UpdatePreferences UpdatePreferencesFile::value() const
{
  std::lock_guard lock(mutex_);
  return value_;
}

void UpdatePreferencesFile::update(const std::function<void(UpdatePreferences&)>& change)
{
  std::lock_guard lock(mutex_);
  UpdatePreferences next = value_;
  change(next);
  fs::create_directories(file_.parent_path());
  fs::path temporary = file_;
  temporary += ".tmp";
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out << toJson(next).dump();
    out.close();
    if (!out)
      throw std::runtime_error("Could not write the update preferences");
  }
  fs::rename(temporary, file_);
  value_ = std::move(next);
}

bool PackageFolder::safe() const
{
  // Windows junctions have their own file type, so they are refused as well.
  std::error_code error;
  return fs::symlink_status(root_, error).type() == fs::file_type::directory;
}

std::string PackageFolder::hash(const std::string& fileName) const
{
  if (!isPackageFileName(fileName) || !safe())
    return {};
  std::error_code error;
  const fs::path file = root_ / fileName;
  return fs::symlink_status(file, error).type() == fs::file_type::regular ? sha256File(file) : std::string();
}

bool PackageFolder::verify(const DownloadedPackage& package) const
{
  return isHash(package.sha256) && hash(package.fileName) == package.sha256;
}

void PackageFolder::remove(const std::string& fileName) const
{
  std::error_code error;
  if (isPackageFileName(fileName) && safe())
    fs::remove(root_ / fileName, error);
}

void PackageFolder::removeLeftovers() const
{
  if (!safe())
    return;
  std::error_code error;
  std::vector<fs::path> leftovers;
  for (fs::directory_iterator it(root_, error), end; !error && it != end; it.increment(error)) {
    const std::string name = it->path().filename().string();
    if (it->is_regular_file(error) && (name.ends_with(".partial") || name.ends_with("-delta.nupkg")))
      leftovers.push_back(it->path());
  }
  for (const auto& file : leftovers)
    fs::remove(file, error);
}

} // namespace shard::update
