#include "shard/library/library_import.h"

#include "shard/util/json.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <regex>
#include <stdexcept>

namespace shard::library {

namespace fs = std::filesystem;

namespace {

std::string errorMessage(const std::error_code& ec)
{
  return ec.message();
}

std::string relativeDisplay(const fs::path& root, const fs::path& path)
{
  std::error_code ec;
  fs::path rel = fs::relative(path, root, ec);
  if (ec)
    return path.filename().string();
  const std::string text = rel.generic_string();
  return text.empty() ? "." : text;
}

bool isInsideRoot(const fs::path& realRoot, const fs::path& candidate)
{
  std::error_code ec;
  const fs::path rel = fs::relative(candidate, realRoot, ec);
  if (ec)
    return false;
  const std::string text = rel.generic_string();
  return text == "." || text.empty() || (text != ".." && text.rfind("../", 0) != 0 && !rel.is_absolute());
}

void walkTree(const fs::path& realRoot, const fs::path& directory, std::vector<std::string>& files, int& skipped,
              std::vector<std::string>& errors)
{
  std::error_code ec;
  fs::directory_iterator it(directory, ec);
  if (ec) {
    errors.push_back("Cannot read folder " + relativeDisplay(realRoot, directory) + ": " + errorMessage(ec));
    return;
  }
  for (; it != fs::directory_iterator(); it.increment(ec)) {
    if (ec) {
      errors.push_back("Cannot read folder " + relativeDisplay(realRoot, directory) + ": " + errorMessage(ec));
      return;
    }
    const fs::path fullPath = it->path();
    std::error_code itemEc;
    const fs::file_status linkStatus = fs::symlink_status(fullPath, itemEc);
    if (itemEc) {
      errors.push_back("Cannot inspect " + relativeDisplay(realRoot, fullPath) + ": " + errorMessage(itemEc));
      continue;
    }
    if (fs::is_symlink(linkStatus)) {
      ++skipped;
      errors.push_back("Skipped symbolic link: " + relativeDisplay(realRoot, fullPath));
      continue;
    }
    std::error_code realEc;
    const fs::path realPath = fs::canonical(fullPath, realEc);
    if (realEc) {
      errors.push_back("Cannot inspect " + relativeDisplay(realRoot, fullPath) + ": " + errorMessage(realEc));
      continue;
    }
    if (!isInsideRoot(realRoot, realPath)) {
      ++skipped;
      errors.push_back("Skipped path outside selected folder: " + relativeDisplay(realRoot, fullPath));
      continue;
    }
    std::error_code statEc;
    const fs::file_status status = fs::status(realPath, statEc);
    if (statEc) {
      errors.push_back("Cannot inspect " + relativeDisplay(realRoot, fullPath) + ": " + errorMessage(statEc));
      continue;
    }
    if (fs::is_directory(status)) {
      walkTree(realRoot, realPath, files, skipped, errors);
    } else if (fs::is_regular_file(status)) {
      const std::string name = fullPath.filename().string();
      if (name.size() >= 4 && util::toLowerAscii(name.substr(name.size() - 4)) == ".mp4")
        files.push_back(realPath.string());
    }
  }
}

std::string humanizeGameName(const std::string& value)
{
  // Same two regex replacements as the TypeScript original:
  //   /[_-]+/g -> " " ; /([a-z\d])([A-Z])/g -> "$1 $2" ; /([A-Z])([A-Z][a-z])/g -> "$1 $2"
  std::string a;
  for (size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '_' || value[i] == '-') {
      a.push_back(' ');
    } else {
      if (i > 0) {
        const char p = value[i - 1];
        const char c = value[i];
        if (((p >= 'a' && p <= 'z') || (p >= '0' && p <= '9')) && c >= 'A' && c <= 'Z')
          a.push_back(' ');
      }
      a.push_back(value[i]);
    }
  }
  std::string b;
  for (size_t i = 0; i < a.size(); ++i) {
    if (i > 0 && i + 1 < a.size()) {
      const char p = a[i - 1], c = a[i], n = a[i + 1];
      if (p >= 'A' && p <= 'Z' && c >= 'A' && c <= 'Z' && n >= 'a' && n <= 'z')
        b.push_back(' ');
    }
    b.push_back(a[i]);
  }
  return util::trimAscii(b);
}

std::optional<int64_t> parseMedalTimestamp(const std::string& value)
{
  if (value.size() != 17)
    return std::nullopt;
  for (char c : value)
    if (c < '0' || c > '9')
      return std::nullopt;
  const int year = std::stoi(value.substr(0, 4));
  const int month = std::stoi(value.substr(4, 2));
  const int day = std::stoi(value.substr(6, 2));
  const int hour = std::stoi(value.substr(8, 2));
  const int minute = std::stoi(value.substr(10, 2));
  const int second = std::stoi(value.substr(12, 2));
  const int ms = std::stoi(value.substr(14, 3));

  std::tm tm{};
  tm.tm_year = year - 1900;
  tm.tm_mon = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min = minute;
  tm.tm_sec = second;
  tm.tm_isdst = -1;
  const std::time_t local = std::mktime(&tm);
  if (local == static_cast<std::time_t>(-1))
    return std::nullopt;
  std::tm check{};
#ifdef _WIN32
  localtime_s(&check, &local);
#else
  localtime_r(&local, &check);
#endif
  if (check.tm_year != year - 1900 || check.tm_mon != month - 1 || check.tm_mday != day ||
      check.tm_hour != hour || check.tm_min != minute || check.tm_sec != second)
    return std::nullopt;
  return static_cast<int64_t>(local) * 1000 + ms;
}

std::string basenameNoExt(const std::string& file)
{
  const fs::path p(file);
  return p.stem().string();
}

std::string truncateUtf16(const std::string& value, size_t limit)
{
  std::string result;
  size_t units = 0;
  for (size_t i = 0; i < value.size();) {
    const unsigned char lead = static_cast<unsigned char>(value[i]);
    size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xe ? 3 : (lead >> 3) == 0x1e ? 4 : 1;
    if (i + length > value.size())
      length = 1;
    const size_t add = length == 4 ? 2 : 1;
    if (units + add > limit)
      break;
    result.append(value, i, length);
    units += add;
    i += length;
  }
  return result.empty() ? "Medal clip" : result;
}

} // namespace

ImportSourceFingerprint sourceFingerprint(const std::string& file, int64_t size, double mtimeMs)
{
  std::error_code ec;
  fs::path normalized = fs::absolute(file, ec);
  if (ec)
    normalized = fs::path(file);
  normalized = normalized.lexically_normal();
  std::string path = normalized.string();
#ifdef _WIN32
  path = util::toLowerAscii(path);
#endif
  return {path, size, mtimeMs};
}

ImportTreeScan scanMp4Tree(const std::string& root)
{
  ImportTreeScan result;
  std::error_code ec;
  const fs::file_status rootStatus = fs::symlink_status(root, ec);
  if (ec || fs::is_symlink(rootStatus) || !fs::is_directory(rootStatus)) {
    result.errors.push_back("Selected path is not a regular folder: " + root);
    return result;
  }
  std::error_code realEc;
  const fs::path realRoot = fs::canonical(root, realEc);
  if (realEc) {
    result.errors.push_back("Cannot open selected folder: " + errorMessage(realEc));
    return result;
  }
  walkTree(realRoot, realRoot, result.files, result.skipped, result.errors);
  std::sort(result.files.begin(), result.files.end());
  return result;
}

MedalImportMetadata medalImportMetadata(const std::string& root, const std::string& file, double modifiedAtMs)
{
  MedalImportMetadata result;
  std::error_code ec;
  fs::path rel = fs::relative(file, root, ec);
  const std::string relText = ec ? std::string() : rel.generic_string();
  std::vector<std::string> components;
  size_t start = 0;
  for (size_t i = 0; i <= relText.size(); ++i) {
    if (i == relText.size() || relText[i] == '/' || relText[i] == '\\') {
      if (i > start)
        components.push_back(relText.substr(start, i - start));
      start = i + 1;
    }
  }
  const std::string folderGame = components.size() > 1 ? util::trimAscii(components[0]) : "";
  const std::string stem = basenameNoExt(file);
  std::string medalGame;
  std::optional<int64_t> medalDate;
  static const std::regex kMedal(R"(^MedalTV(.+?)(\d{17})$)", std::regex::icase);
  std::smatch match;
  if (std::regex_match(stem, match, kMedal)) {
    medalGame = humanizeGameName(match[1].str());
    medalDate = parseMedalTimestamp(match[2].str());
  }
  if (!folderGame.empty())
    result.game = folderGame;
  else if (!medalGame.empty())
    result.game = medalGame;
  if (medalDate)
    result.createdAt = *medalDate;
  else if (std::isfinite(modifiedAtMs) && modifiedAtMs > 0)
    result.createdAt = static_cast<int64_t>(modifiedAtMs);
  else
    result.createdAt = static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  return result;
}

std::string validateClipBasename(const std::string& input)
{
  std::string name = util::trimAscii(input);
  if (name.size() >= 4 && util::toLowerAscii(name.substr(name.size() - 4)) == ".mp4")
    name.resize(name.size() - 4);
  if (name.empty() || name == "." || name == "..")
    throw std::runtime_error("Enter a valid clip name");
  for (unsigned char c : name) {
    if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*')
      throw std::runtime_error("Clip names cannot contain \\/:*?\"<>| or control characters");
  }
  if (!name.empty() && (name.back() == ' ' || name.back() == '.'))
    throw std::runtime_error("Clip names cannot end with a space or period");
  if (name.size() > 240)
    throw std::runtime_error("Clip name is too long");
  const std::string deviceName = util::toLowerAscii(name.substr(0, name.find('.')));
  static const std::regex kDevice(R"(^(con|prn|aux|nul|com[1-9]|lpt[1-9])$)");
  if (std::regex_match(deviceName, kDevice))
    throw std::runtime_error("That name is reserved by Windows");
  return name;
}

std::string copyMp4ToUniquePath(const std::string& source, const std::string& destinationDirectory)
{
  std::error_code ec;
  fs::create_directories(destinationDirectory, ec);
  const std::string sourceBase = basenameNoExt(source);
  for (int collision = 0; collision < 10000; ++collision) {
    const std::string suffix = collision == 0 ? "" : " (" + std::to_string(collision + 1) + ")";
    const std::string base = truncateUtf16(sourceBase, 250 - suffix.size());
    const fs::path destination = fs::path(destinationDirectory) / (base + suffix + ".mp4");
    std::error_code copyEc;
    if (fs::copy_file(source, destination, fs::copy_options::none, copyEc))
      return destination.string();
    if (fs::exists(destination, copyEc))
      continue;
    if (!copyEc && fs::exists(destination))
      continue;
    if (copyEc && copyEc.value() == static_cast<int>(std::errc::file_exists))
      continue;
    throw std::runtime_error("Could not copy " + source + " to " + destination.string() + ": " + copyEc.message());
  }
  throw std::runtime_error("Could not choose an unused filename for " + fs::path(source).filename().string());
}

} // namespace shard::library
