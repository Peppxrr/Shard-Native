#include "services/own_files.h"

#include "services/text.h"

#include "shard/contract/settings.h"
#include "shard/library/library.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <optional>
#include <set>
#include <system_error>

namespace shard::ui::services {

namespace fs = std::filesystem;

namespace {

constexpr std::array kVideoFolders = {"clips", "recordings", "editor"};
constexpr std::array kLibraryFiles = {"library.db", "library.db-wal", "library.db-shm", "thumbs"};

// For comparing only.
std::string key(const fs::path& path)
{
  const std::u8string utf8 = path.lexically_normal().generic_u8string();
  std::string text(utf8.begin(), utf8.end());
#ifdef _WIN32
  text = lowerText(text);
#endif
  while (text.size() > 1 && text.back() == '/')
    text.pop_back();
  return text;
}

bool inside(const fs::path& file, const fs::path& folder)
{
  const std::string base = key(folder), path = key(file);
  return !base.empty() && path.size() > base.size() && path.starts_with(base) && path[base.size()] == '/';
}

contract::Settings savedSettings(const fs::path& userData)
{
  const auto text = readTextFile(fromPath(userData / "settings.json"), 16 << 20);
  return text ? contract::loadSettingsText(*text) : contract::makeDefaultSettings();
}

// Nothing when there is a library that cannot be read.
std::optional<std::vector<contract::ClipRecord>> savedClips(const fs::path& userData)
{
  std::error_code error;
  if (!fs::is_regular_file(userData / "library.db", error))
    return std::vector<contract::ClipRecord>();
  try {
    return library::Library(fromPath(userData)).list();
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

bool isShards(const fs::path& userData)
{
  std::error_code error;
  return userData.has_relative_path() &&
         (fs::is_regular_file(userData / "settings.json", error) || fs::is_regular_file(userData / "library.db", error));
}

// A link is deleted, never what it points to.
void removeTree(const fs::path& path, std::vector<std::string>& left)
{
  std::error_code error;
  if (fs::symlink_status(path, error).type() == fs::file_type::directory) {
    const size_t before = left.size();
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(path, error), end; !error && it != end; it.increment(error))
      entries.push_back(it->path());
    for (const fs::path& entry : entries)
      removeTree(entry, left);
    if (left.size() > before)
      return; // says it already
  }
  fs::remove(path, error);
  if (error)
    left.push_back(fromPath(path));
}

// The storage folder a capture is in: above "clips" or "recordings".
fs::path storageOf(const fs::path& video)
{
  for (fs::path folder = video.parent_path(); folder.has_relative_path(); folder = folder.parent_path())
    if (const std::string name = lowerText(fromPath(folder.filename())); name == "clips" || name == "recordings")
      return folder.parent_path();
  return video.parent_path();
}

} // namespace

OwnFiles findOwnFiles(const std::string& userDataDir)
{
  OwnFiles found;
  const fs::path userData = toPath(userDataDir);
  found.folders.push_back(userDataDir);
  if (!isShards(userData))
    return found;
  std::vector<fs::path> bases = {userData};
  const auto addBase = [&](const fs::path& base) {
    if (base.empty() || std::any_of(bases.begin(), bases.end(), [&](const fs::path& other) { return key(other) == key(base); }))
      return;
    bases.push_back(base);
    if (!inside(base, userData))
      found.folders.push_back(fromPath(base));
  };
  std::error_code error;
  if (const fs::path chosen = toPath(trimText(savedSettings(userData).storage.clipsDir)); !chosen.empty() && fs::is_directory(chosen, error))
    addBase(chosen);

  auto saved = savedClips(userData);
  found.unreadable = !saved;
  std::vector<contract::ClipRecord> clips = saved ? std::move(*saved) : std::vector<contract::ClipRecord>();
  std::erase_if(clips, [](const contract::ClipRecord& clip) {
    std::error_code missing;
    return !fs::is_regular_file(toPath(clip.path), missing);
  });
  const auto isCapture = [](const contract::ClipRecord& clip) { return clip.source != "edited" && !clip.importedFrom; };
  // Also where captures went before the user chose another storage folder.
  for (const auto& clip : clips)
    if (isCapture(clip) && !inside(toPath(clip.path), userData))
      addBase(storageOf(toPath(clip.path)));
  for (const auto& clip : clips) {
    const fs::path file = toPath(clip.path);
    const bool own = isCapture(clip) || inside(file, userData) || std::any_of(bases.begin(), bases.end(), [&](const fs::path& base) {
      return std::any_of(kVideoFolders.begin(), kVideoFolders.end(), [&](const char* name) { return inside(file, base / name); });
    });
    if (!own) {
      ++found.elsewhere;
      continue;
    }
    ++found.videos;
    found.videoBytes += clip.sizeBytes;
    if (!inside(file, userData))
      found.outside.push_back(clip.path);
  }
  return found;
}

std::vector<std::string> removeOwnFiles(const std::string& userDataDir, Keep keep)
{
  std::vector<std::string> left;
  const fs::path userData = toPath(userDataDir);
  if (keep == Keep::Everything || !isShards(userData))
    return left;
  std::error_code error;

  std::set<std::string> kept;
  contract::Settings settings = contract::makeDefaultSettings();
  if (keep == Keep::Clips) {
    const auto clips = savedClips(userData);
    if (!clips)
      return {fromPath(userData / "library.db")};
    // Where clips go and how many are kept belongs to them: with the default
    // limit, the next installation could start deleting the oldest.
    settings.storage = savedSettings(userData).storage;
    for (const char* name : kVideoFolders)
      kept.insert(key(userData / name));
    for (const char* name : kLibraryFiles)
      kept.insert(key(userData / name));
    const auto keepTop = [&](const fs::path& path) {
      if (inside(path, userData))
        kept.insert(key(userData / *toPath(key(path).substr(key(userData).size() + 1)).begin()));
    };
    for (const auto& clip : *clips)
      keepTop(toPath(clip.path));
    keepTop(toPath(trimText(settings.storage.clipsDir)));
  } else {
    const OwnFiles found = findOwnFiles(userDataDir);
    std::vector<fs::path> emptied;
    for (const std::string& video : found.outside) {
      const fs::path file = toPath(video);
      removeTree(file, left);
      emptied.push_back(file.parent_path());
    }
    // Folders of games, then "clips" itself, as far as nothing else is in them.
    for (fs::path folder : emptied)
      for (size_t i = 1; i < found.folders.size(); ++i)
        for (const fs::path base = toPath(found.folders[i]); inside(folder, base); folder = folder.parent_path())
          if (fs::remove(folder, error); error)
            break;
  }

  std::vector<fs::path> entries;
  for (fs::directory_iterator it(userData, error), end; !error && it != end; it.increment(error))
    if (!kept.contains(key(it->path())))
      entries.push_back(it->path());
  for (const fs::path& entry : entries)
    removeTree(entry, left);
  if (keep == Keep::Nothing) {
    fs::remove(userData, error); // stays when something in it could not be deleted
  } else {
    std::string problem;
    if (!writeFileAtomic(fromPath(userData / "settings.json"), contract::serializeSettings(settings), problem))
      left.push_back(fromPath(userData / "settings.json"));
  }
  return left;
}

} // namespace shard::ui::services
