#include "services/icon_service.h"

#include "platform/environment.h"
#include "services/image_file.h"
#include "services/text.h"

extern "C" {
#include <libavutil/mem.h>
#include <libavutil/sha.h>
}

#include <algorithm>
#include <cstdlib>
#include <regex>
#include <set>

namespace shard::ui::services {

namespace fs = std::filesystem;
using contract::GameIconRequest;

namespace {

#ifdef _WIN32
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

constexpr auto kNoCase = std::regex::icase | std::regex::optimize;

bool matches(const std::string& text, const std::regex& pattern)
{
  return std::regex_search(text, pattern);
}

std::string lowerName(const fs::path& path)
{
  return lowerText(fromPath(path.filename()));
}

std::string sha1(const std::string& text)
{
  AVSHA* state = av_sha_alloc();
  uint8_t digest[20] = {};
  av_sha_init(state, 160);
  av_sha_update(state, reinterpret_cast<const uint8_t*>(text.data()), static_cast<unsigned>(text.size()));
  av_sha_final(state, digest);
  av_free(state);
  std::string out;
  for (const uint8_t byte : digest) {
    out += "0123456789abcdef"[byte >> 4];
    out += "0123456789abcdef"[byte & 15];
  }
  return out;
}

// The program's name without build suffixes, for comparing with the title.
std::string stem(std::string name)
{
  static const std::regex shipping("([-_](win64|win32|x64|shipping|dx11|dx12|vulkan|egs|steam))+$", std::regex::optimize);
  name = lowerText(name);
  if (name.size() > 4 && name.ends_with(".exe"))
    name.resize(name.size() - 4);
  name = std::regex_replace(name, shipping, "");
  std::erase_if(name, [](char c) { return !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')); });
  return name;
}

// Folders that hold build output; what is above them holds the launcher.
bool isBuildFolder(const fs::path& folder)
{
  static const std::regex names("^(win64|win32|x64|x86|x86_64|binaries|bin|engine|shipping|retail)$", kNoCase);
  return matches(fromPath(folder.filename()), names);
}

fs::path shippedRoot(const fs::path& folder)
{
  fs::path current = folder;
  while (isBuildFolder(current) && current.has_parent_path() && current.parent_path() != current)
    current = current.parent_path();
  // Unreal keeps <Project>/Binaries/Win64 below the install folder.
  std::error_code ec;
  if (current != folder && fs::exists(current.parent_path() / "Engine", ec))
    current = current.parent_path();
  return current;
}

template <class Visit> void eachEntry(const fs::path& folder, Visit visit)
{
  std::error_code ec;
  for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
       it.increment(ec))
    visit(*it);
}

// Breadth first and bounded: an install folder can hold a whole disk.
std::vector<fs::path> findPrograms(const fs::path& root, const std::set<std::string>& names)
{
  std::vector<fs::path> found, level = {root};
  int visited = 0;
  for (int depth = 0; depth <= 4 && !level.empty(); ++depth) {
    std::vector<fs::path> next;
    for (const auto& folder : level) {
      if (++visited > 400)
        return found;
      eachEntry(folder, [&](const fs::directory_entry& entry) {
        std::error_code ec;
        if (entry.is_regular_file(ec) && names.contains(lowerName(entry.path())))
          found.push_back(entry.path());
        else if (entry.is_directory(ec) && !entry.is_symlink(ec))
          next.push_back(entry.path());
      });
    }
    level = std::move(next);
  }
  return found;
}

// Programs that run a game written for them: their own icon is the runtime's.
bool isRuntime(const std::string& name)
{
  static const std::regex runtime("^(javaw?|pythonw?|node|electron|mono|dotnet|dosbox.*|love)\\.exe$", kNoCase);
  return matches(name, runtime);
}

// One name contains the other, as "Peak" and PEAK.exe, after stem().
bool sameName(const std::string& title, const std::string& other)
{
  return !title.empty() && !other.empty() && (title.find(other) != std::string::npos || other.find(title) != std::string::npos);
}

std::string environment(const char* name)
{
  const char* value = std::getenv(name);
  return value ? value : "";
}

// ------------------------------------------------------------------ Steam

struct Steam {
  std::vector<fs::path> roots;             // with a library cache
  std::map<std::string, std::string> apps; // lower-case install folder -> app id
  std::vector<std::string> installs;       // install folders, whole paths
};

std::string firstMatch(const std::string& text, const std::regex& pattern)
{
  std::smatch match;
  return std::regex_search(text, match, pattern) ? match[1].str() : std::string();
}

const Steam& steam()
{
  static const Steam found = [] {
    Steam out;
    std::vector<fs::path> candidates;
    if (kWindows) {
      for (const char* base : {"ProgramFiles(x86)", "ProgramFiles"})
        if (const std::string folder = environment(base); !folder.empty())
          candidates.push_back(toPath(folder) / "Steam");
    } else {
      const fs::path home = toPath(environment("HOME"));
      candidates = {home / ".local/share/Steam", home / ".steam/steam",
                    home / ".var/app/com.valvesoftware.Steam/.local/share/Steam"};
    }
    std::error_code ec;
    std::set<fs::path> libraries;
    for (const auto& root : candidates)
      if (fs::exists(root / "appcache" / "librarycache", ec)) {
        out.roots.push_back(root);
        libraries.insert(root);
        const std::string text = readTextFile(fromPath(root / "steamapps" / "libraryfolders.vdf"), 4 << 20).value_or("");
        static const std::regex entry("\"path\"\\s+\"([^\"]+)\"");
        for (std::sregex_iterator it(text.begin(), text.end(), entry), end; it != end; ++it) {
          std::string path = (*it)[1];
          for (size_t at = 0; (at = path.find("\\\\", at)) != std::string::npos; ++at)
            path.erase(at, 1);
          libraries.insert(toPath(path));
        }
      }
    for (const auto& library : libraries)
      eachEntry(library / "steamapps", [&](const fs::directory_entry& file) {
        static const std::regex manifest("^appmanifest_\\d+\\.acf$"), appId("\"appid\"\\s+\"(\\d+)\""),
            folder("\"installdir\"\\s+\"([^\"]+)\"");
        if (!matches(fromPath(file.path().filename()), manifest))
          return;
        const std::string text = readTextFile(fromPath(file.path()), 1 << 20).value_or("");
        const std::string id = firstMatch(text, appId), name = firstMatch(text, folder);
        if (!id.empty() && !name.empty()) {
          out.apps[lowerText(name)] = id;
          out.installs.push_back(fromPath(library / "steamapps" / "common" / toPath(name)));
        }
      });
    return out;
  }();
  return found;
}

// Built once, on the icon worker, the first time a program is looked for by name.
const InstalledPrograms& steamPrograms()
{
  static const InstalledPrograms programs(steam().installs);
  return programs;
}

std::string steamIcon(const GameIconRequest& request)
{
  static const std::regex digits("^\\d+$"), inLibrary("steamapps[\\\\/]common[\\\\/]([^\\\\/]+)", kNoCase),
      iconFile("^[0-9a-f]{40}\\.(jpg|png)$", kNoCase);
  std::set<std::string> ids;
  for (const auto& launcher : request.launchers)
    if (launcher.type == "steam" && matches(launcher.id, digits))
      ids.insert(launcher.id);
  // Games found through a running process carry only their path.
  std::vector<std::string> paths = request.installPaths;
  paths.push_back(request.path.value_or(""));
  for (const auto& path : paths)
    if (const auto it = steam().apps.find(lowerText(firstMatch(path, inLibrary))); it != steam().apps.end())
      ids.insert(it->second);
  for (const auto& root : steam().roots)
    for (const auto& id : ids) {
      const fs::path cache = root / "appcache" / "librarycache";
      // Today <app>/<icon sha1>.jpg beside the header and library pictures;
      // earlier <app>_icon.jpg.
      std::string found;
      eachEntry(cache / id, [&](const fs::directory_entry& file) {
        if (found.empty() && matches(fromPath(file.path().filename()), iconFile))
          found = fromPath(file.path());
      });
      std::error_code ec;
      if (found.empty() && fs::exists(cache / (id + "_icon.jpg"), ec))
        found = fromPath(cache / (id + "_icon.jpg"));
      if (!found.empty())
        return found;
    }
  return {};
}

// ---------------------------------------------------------- Linux desktop

struct DesktopEntry {
  std::string id, name, program, windowClass, icon;
};

std::vector<fs::path> dataFolders()
{
  const fs::path home = toPath(environment("HOME"));
  const std::string own = environment("XDG_DATA_HOME");
  std::vector<fs::path> folders = {own.empty() ? home / ".local/share" : toPath(own)};
  std::string list = environment("XDG_DATA_DIRS");
  if (list.empty())
    list = "/usr/local/share:/usr/share";
  for (size_t start = 0; start <= list.size();) {
    const size_t end = std::min(list.find(':', start), list.size());
    if (end > start)
      folders.push_back(toPath(list.substr(start, end - start)));
    start = end + 1;
  }
  folders.push_back(home / ".local/share/flatpak/exports/share");
  folders.push_back("/var/lib/flatpak/exports/share");
  return folders;
}

const std::vector<DesktopEntry>& desktopEntries()
{
  static const std::vector<DesktopEntry> entries = [] {
    std::vector<DesktopEntry> out;
    for (const auto& folder : dataFolders())
      eachEntry(folder / "applications", [&](const fs::directory_entry& file) {
        if (file.path().extension() != ".desktop")
          return;
        const std::string text = readTextFile(fromPath(file.path()), 1 << 20).value_or("");
        DesktopEntry entry;
        entry.id = lowerText(fromPath(file.path().stem()));
        bool inside = false;
        for (size_t start = 0; start < text.size();) {
          const size_t end = std::min(text.find('\n', start), text.size());
          const std::string line = trimText(std::string_view(text).substr(start, end - start));
          start = end + 1;
          if (line.starts_with('['))
            inside = line == "[Desktop Entry]";
          const size_t equals = line.find('=');
          if (!inside || equals == std::string::npos)
            continue;
          const std::string key = line.substr(0, equals), value = trimText(std::string_view(line).substr(equals + 1));
          if (key == "Name")
            entry.name = lowerText(value);
          else if (key == "Exec")
            entry.program = desktopExecProgram(value);
          else if (key == "StartupWMClass")
            entry.windowClass = lowerText(value);
          else if (key == "Icon")
            entry.icon = value;
        }
        if (!entry.icon.empty())
          out.push_back(std::move(entry));
      });
    return out;
  }();
  return entries;
}

std::string themeIcon(const std::string& icon)
{
  std::error_code ec;
  if (icon.starts_with('/'))
    return fs::exists(toPath(icon), ec) ? icon : "";
  for (const auto& folder : dataFolders()) {
    for (const char* size : {"128x128", "96x96", "64x64", "256x256", "512x512", "48x48"})
      if (const fs::path file = folder / "icons/hicolor" / size / "apps" / toPath(icon + ".png"); fs::exists(file, ec))
        return fromPath(file);
    if (const fs::path file = folder / "pixmaps" / toPath(icon + ".png"); fs::exists(file, ec))
      return fromPath(file);
  }
  return {};
}

std::string desktopIcon(const std::vector<std::string>& programs, const std::string& title)
{
  if (kWindows)
    return {};
  std::set<std::string> stems;
  for (std::string name : programs) {
    name = lowerText(name);
    if (name.ends_with(".exe"))
      name.resize(name.size() - 4);
    if (!name.empty())
      stems.insert(name);
  }
  const auto fits = [&](const DesktopEntry& entry) {
    if (stems.contains(entry.program) || stems.contains(entry.windowClass) || stems.contains(entry.id))
      return true;
    for (const auto& name : stems)
      if (entry.id.ends_with("." + name) || entry.program.ends_with("." + name))
        return true;
    return !title.empty() && entry.name == lowerText(title);
  };
  const auto& entries = desktopEntries();
  const auto it = std::find_if(entries.begin(), entries.end(), fits);
  return it == entries.end() ? std::string() : themeIcon(it->icon);
}

bool writeProgramIcon(const std::string& program, const std::string& target)
{
  const auto icon = program.empty() ? std::nullopt : platform::programIcon(program);
  std::string error;
  return icon && writePng(*icon, target, error);
}

bool writeWindowIcon(const std::string& program, const std::string& target)
{
  const auto icon = platform::windowIcon(program);
  std::string error;
  return icon && writePng(*icon, target, error);
}

} // namespace

std::string desktopExecProgram(const std::string& exec)
{
  std::vector<std::string> words;
  for (size_t at = exec.find_first_not_of(" \t"); at != std::string::npos;) {
    const size_t end = std::min(exec.find_first_of(" \t", at), exec.size());
    if (exec[at] != '%')
      words.push_back(exec.substr(at, end - at));
    at = exec.find_first_not_of(" \t", end);
  }
  size_t i = 0;
  const auto name = [&](size_t index) {
    std::string word = index < words.size() ? words[index] : "";
    std::erase(word, '"');
    return lowerText(fileName(word));
  };
  if (name(i) == "env")
    ++i;
  static const std::regex assignment("^\\w+=");
  while (i < words.size() && matches(words[i], assignment))
    ++i;
  if (name(i) != "flatpak")
    return name(i);
  for (++i; i < words.size(); ++i)
    if (!words[i].starts_with('-') && words[i] != "run")
      return lowerText(words[i]);
  return {};
}

InstalledPrograms::InstalledPrograms(const std::vector<std::string>& folders)
{
  // Windows programs only: Steam's Linux games are found through their
  // install folder, and their files have no extension to tell them apart.
  const auto take = [&](const fs::directory_entry& entry, const std::string& folder) {
    std::error_code ec;
    if (const std::string name = lowerName(entry.path()); name.ends_with(".exe") && entry.is_regular_file(ec))
      files_[name].push_back({fromPath(entry.path()), folder});
  };
  // Bounded: a library can hold hundreds of games.
  int listed = 0;
  for (const auto& folder : folders) {
    std::vector<fs::path> below;
    eachEntry(toPath(folder), [&](const fs::directory_entry& entry) {
      std::error_code ec;
      if (entry.is_directory(ec) && !entry.is_symlink(ec))
        below.push_back(entry.path());
      else
        take(entry, folder);
    });
    for (const auto& inner : below) {
      if (++listed > 4000)
        return;
      eachEntry(inner, [&](const fs::directory_entry& entry) { take(entry, folder); });
    }
  }
}

std::optional<InstalledPrograms::Found> InstalledPrograms::find(const std::string& name) const
{
  // Many games have one; a single game in this library says nothing about
  // the one the user meant.
  static const std::regex vague("^(launcher|game|start|play|run|client|app|main|loader|bootstrap(per)?)(32|64)?\\.exe$",
                                kNoCase);
  const auto it = files_.find(lowerText(name));
  if (it == files_.end() || matches(it->first, vague))
    return std::nullopt;
  // Twice in one game, as a copy below a tools folder, is still that game.
  for (const auto& file : it->second)
    if (file.folder != it->second.front().folder)
      return std::nullopt;
  return it->second.front(); // the one nearest the install folder
}

std::vector<std::string> gameIconCandidates(const GameIconRequest& request)
{
  // These carry another product's icon, or none.
  static const std::regex helper("anti.?cheat|^eac|battleye|_be\\.exe$|^beservice|start_protected_game|crash|report|unins|"
                                 "setup|install|redist|prereq|dxsetup|updat|patcher|helper|cefprocess|bugsplat|dump",
                                 kNoCase);
  std::set<std::string> names;
  for (const auto& program : request.executables)
    names.insert(lowerText(program));
  std::set<fs::path> known, roots;
  for (const auto& path : request.installPaths)
    if (toPath(path).is_absolute())
      roots.insert(toPath(path).lexically_normal());
  if (request.path && !request.path->empty()) {
    const fs::path path = toPath(*request.path).lexically_normal();
    known.insert(path);
    roots.insert(path.parent_path());
  }
  for (const auto& root : std::vector<fs::path>(roots.begin(), roots.end()))
    for (auto& file : findPrograms(root, names))
      known.insert(std::move(file));
  for (const auto& file : known)
    roots.insert(file.parent_path());
  for (const auto& root : std::vector<fs::path>(roots.begin(), roots.end()))
    roots.insert(shippedRoot(root));

  std::set<fs::path> candidates = known;
  for (const auto& root : roots)
    eachEntry(root, [&](const fs::directory_entry& entry) {
      std::error_code ec;
      if (entry.is_regular_file(ec) && lowerName(entry.path()).ends_with(".exe"))
        candidates.insert(entry.path());
    });

  const std::string title = stem(request.name);
  std::vector<std::pair<int, std::string>> ranked;
  for (const auto& file : candidates) {
    const std::string name = lowerName(file);
    if (matches(name, helper) || isRuntime(name))
      continue;
    int score = names.contains(name) ? 3 : 0;
    if (sameName(title, stem(name)))
      score += 4;
    if (roots.contains(file.parent_path()) && !isBuildFolder(file.parent_path()))
      score += 1;
    if (score > 0)
      ranked.emplace_back(score, fromPath(file));
  }
  std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<std::string> out;
  for (size_t i = 0; i < ranked.size() && i < 8; ++i)
    out.push_back(std::move(ranked[i].second));
  return out;
}

std::string IconService::cached(const std::string& key, const std::string& diskKey,
                                const std::function<std::string(const std::string&)>& find)
{
  if (const auto it = found_.find(key); it != found_.end())
    return it->second;
  std::error_code ec;
  const fs::path folder = toPath(options_.userDataDir) / "icon-cache";
  if (!std::exchange(legacyRemoved_, true)) {
    fs::remove_all(toPath(options_.userDataDir) / "game-icons", ec); // of an earlier version
    fs::create_directories(folder, ec);
  }
  const std::string target = fromPath(folder / (sha1(diskKey) + ".png"));
  std::string icon = fs::exists(toPath(target), ec) ? target : find(target);
  return found_[key] = std::move(icon);
}

template <class Find> void IconService::run(Find find, Callback<Icons> done)
{
  const auto reply = [executor = options_.executor, done = std::move(done)](Icons icons) {
    if (done)
      executor([done, icons = std::move(icons)] { done(Result<Icons>::success(icons)); });
  };
  if (!worker_.post([this, find = std::move(find), reply] {
        Icons icons;
        try {
          find(icons);
        } catch (const std::exception& e) {
          options_.log("[icons] " + sanitizeUtf8(e.what()));
        }
        reply(std::move(icons));
      }))
    reply({});
}

std::string IconService::gameIcon(GameIconRequest request)
{
  // A game first seen while it was not running is looked up again once its
  // path is known.
  const std::string key = "game:" + request.id + ":" + request.path.value_or("");
  const bool running = request.path && !request.path->empty();
  // Java or Python run the game: the icon of their file is theirs, and the
  // game names itself only on its window.
  const bool hosted = running && isRuntime(fileName(*request.path));
  const std::string icon = cached(key, "game:" + request.id, [&](const std::string& target) {
    // A game added by hand knows only its program's name. The one Steam game
    // with a program of that name is its install, if the names agree.
    const std::string title = stem(request.name);
    if (!running && request.installPaths.empty())
      for (const auto& program : request.executables) {
        const auto found = isRuntime(program) ? std::nullopt : steamPrograms().find(program);
        if (found && (sameName(title, stem(program)) || sameName(title, stem(lowerName(toPath(found->folder)))))) {
          request.installPaths = {found->folder};
          break;
        }
      }
    if (hosted) {
      if (std::string found = steamIcon(request); !found.empty())
        return found;
      if (writeWindowIcon(*request.path, target))
        return target;
    }
    if (kWindows)
      for (const auto& program : gameIconCandidates(request))
        if (writeProgramIcon(program, target))
          return target;
    std::string found = steamIcon(request);
    if (found.empty())
      found = desktopIcon(request.executables, request.name);
    if (found.empty() && running && !hosted && writeWindowIcon(*request.path, target))
      found = target;
    return found;
  });
  // A game that has just started may not show its window yet.
  if (icon.empty() && running)
    found_.erase(key);
  return icon;
}

void IconService::games(std::vector<GameIconRequest> requests, Callback<Icons> done)
{
  run(
      [this, requests = std::move(requests)](Icons& icons) {
        for (const auto& request : requests)
          if (const std::string icon = gameIcon(request); !icon.empty())
            icons[request.id] = icon;
      },
      std::move(done));
}

void IconService::programs(std::vector<std::string> names, Callback<Icons> done)
{
  run(
      [this, names = std::move(names)](Icons& icons) {
        static const std::regex plain("^[\\w .+()-]{1,128}$");
        std::optional<std::vector<platform::RunningProgram>> running;
        size_t count = 0;
        for (const auto& name : names) {
          const std::string program = lowerText(trimText(name));
          if (!matches(program, plain) || ++count > 64)
            continue;
          const std::string key = "app:" + program;
          const std::string icon = cached(key, key, [&](const std::string& target) -> std::string {
            if (!kWindows)
              return desktopIcon({program}, "");
            if (!running)
              running = platform::runningPrograms();
            for (const auto& entry : *running)
              if (entry.exe == program && writeProgramIcon(platform::programPath(entry.pid), target))
                return target;
            // Not running: a tool that came with a Steam game, such as a mod
            // updater or a settings program.
            if (const auto found = steamPrograms().find(program); found && writeProgramIcon(found->path, target))
              return target;
            return {};
          });
          if (icon.empty())
            found_.erase(key); // not running yet or not installed; looked for again next time
          else
            icons[name] = icon;
        }
      },
      std::move(done));
}

} // namespace shard::ui::services
