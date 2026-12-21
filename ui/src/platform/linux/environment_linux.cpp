#include "platform/environment.h"

#include <clocale>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <langinfo.h>
#include <locale.h>
#include <map>
#include <sstream>
#include <unistd.h>

namespace shard::ui::platform {

namespace {

namespace fs = std::filesystem;

std::string env(const char* name)
{
  const char* value = std::getenv(name);
  return value ? value : "";
}

std::string readFile(const std::string& path)
{
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

std::string home()
{
  const std::string value = env("HOME");
  return value.empty() ? "." : value;
}

std::string configHome()
{
  const std::string value = env("XDG_CONFIG_HOME");
  return value.empty() ? home() + "/.config" : value;
}

// XDG_DESKTOP_DIR="$HOME/Desktop" from user-dirs.dirs, which the user's
// language may have renamed.
std::string userFolder(const std::string& key, const std::string& fallback)
{
  std::istringstream lines(readFile(configHome() + "/user-dirs.dirs"));
  for (std::string line; std::getline(lines, line);) {
    if (line.rfind(key + "=\"", 0) != 0 || line.back() != '"')
      continue;
    std::string value = line.substr(key.size() + 2, line.size() - key.size() - 3);
    if (value.rfind("$HOME", 0) == 0)
      value = home() + value.substr(5);
    std::error_code ec;
    if (fs::is_directory(value, ec))
      return value;
  }
  const std::string folder = home() + "/" + fallback;
  std::error_code ec;
  return fs::is_directory(folder, ec) ? folder : home();
}

std::string lower(std::string text)
{
  for (char& c : text)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return text;
}

std::string baseName(const std::string& path)
{
  const size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The locale the user chose for dates: LC_ALL, LC_TIME, LANG.
std::string timeLocale()
{
  for (const char* name : {"LC_ALL", "LC_TIME", "LANG"})
    if (const std::string value = env(name); !value.empty())
      return value;
  return "C";
}

std::string format(const std::tm& time, const char* pattern, locale_t locale)
{
  char text[128];
  const size_t length = locale ? strftime_l(text, sizeof(text), pattern, &time, locale) : strftime(text, sizeof(text), pattern, &time);
  return std::string(text, length);
}

} // namespace

std::string executablePath()
{
  std::error_code ec;
  return fs::read_symlink("/proc/self/exe", ec).string();
}

std::string desktopFolder() { return userFolder("XDG_DESKTOP_DIR", "Desktop"); }
std::string documentsFolder() { return userFolder("XDG_DOCUMENTS_DIR", "Documents"); }

// A Windows game under Wine shows as its .exe, like on Windows: argv[0] names
// it while the image is the Wine loader.
std::vector<RunningProgram> runningPrograms()
{
  std::map<std::string, RunningProgram> programs;
  DIR* proc = opendir("/proc");
  if (!proc)
    return {};
  while (const dirent* entry = readdir(proc)) {
    const std::string pid = entry->d_name;
    if (pid.empty() || pid.find_first_not_of("0123456789") != std::string::npos)
      continue;
    const std::string folder = "/proc/" + pid;
    const std::string commandLine = readFile(folder + "/cmdline");
    if (commandLine.empty())
      continue; // kernel threads
    std::error_code ec;
    std::string image = baseName(fs::read_symlink(folder + "/exe", ec).string());
    if (const size_t deleted = image.rfind(" (deleted)"); deleted != std::string::npos && deleted + 10 == image.size())
      image.resize(deleted);
    const std::string argv0 = baseName(commandLine.substr(0, commandLine.find('\0')));
    const bool wine = lower(argv0).size() > 4 && lower(argv0).ends_with(".exe") &&
                      (image.empty() || image == "wine" || image == "wine64" || image == "wine-preloader" ||
                       image == "wine64-preloader" || image != argv0);
    std::string comm = readFile(folder + "/comm");
    while (!comm.empty() && (comm.back() == '\n' || comm.back() == ' '))
      comm.pop_back();
    const std::string exe = lower(wine ? argv0 : image.empty() ? comm : image);
    if (!exe.empty() && !programs.contains(exe))
      programs[exe] = {exe, std::atoi(pid.c_str()), {}};
  }
  closedir(proc);
  std::vector<RunningProgram> out;
  for (auto& [name, program] : programs)
    out.push_back(std::move(program));
  return out;
}

std::string programPath(int pid)
{
  std::error_code ec;
  return fs::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec).string();
}

// "de_DE.UTF-8" -> "de-DE".
std::string regionName()
{
  std::string name = timeLocale();
  name = name.substr(0, name.find_first_of(".@"));
  for (char& c : name)
    if (c == '_')
      c = '-';
  return name.empty() || name == "C" || name == "POSIX" ? "en-US" : name;
}

LocalTime formatLocalTime(int64_t epochMs)
{
  const std::time_t seconds = static_cast<std::time_t>(epochMs / 1000);
  std::tm local{};
  if (!localtime_r(&seconds, &local))
    return {};
  const locale_t locale = newlocale(LC_TIME_MASK, timeLocale().c_str(), static_cast<locale_t>(nullptr));
  LocalTime out;
  out.year = local.tm_year + 1900;
  // The region's own order of day, month and year comes from its date
  // format, with the month as a short name.
  const std::string order = locale ? nl_langinfo_l(D_FMT, locale) : "%m/%d/%y";
  const size_t day = order.find("%d"), month = order.find_first_of("mbB", order.find('%'));
  const bool dayFirst = day != std::string::npos && month != std::string::npos && day < month;
  out.monthDay = format(local, dayFirst ? "%e %b" : "%b %e", locale);
  out.date = out.monthDay + format(local, dayFirst ? " %Y" : ", %Y", locale);
  // 24 hours where the region's time format has them.
  const std::string clock = locale ? nl_langinfo_l(T_FMT, locale) : "%H:%M:%S";
  out.time = format(local, clock.find("%I") != std::string::npos || clock.find("%r") != std::string::npos ? "%l:%M %p" : "%H:%M", locale);
  for (std::string* text : {&out.monthDay, &out.date, &out.time}) {
    while (!text->empty() && text->front() == ' ')
      text->erase(0, 1);
    for (size_t at; (at = text->find("  ")) != std::string::npos;)
      text->erase(at, 1);
  }
  if (locale)
    freelocale(locale);
  return out;
}

std::optional<media::Image> programIcon(const std::string&)
{
  return std::nullopt; // ELF files carry no icons; the icon service reads desktop entries
}

std::optional<media::Image> windowIcon(const std::string&)
{
  return std::nullopt; // Wayland shows no program the windows of another
}

bool relaunch(const std::vector<std::string>& args, std::string& error)
{
  // An AppImage starts again through its image file.
  const std::string image = env("APPIMAGE");
  const std::string program = image.empty() ? executablePath() : image;
  std::vector<std::string> all = {program};
  all.insert(all.end(), args.begin(), args.end());
  const pid_t child = fork();
  if (child < 0) {
    error = "fork failed";
    return false;
  }
  if (child == 0) {
    setsid(); // not ended with this process's group
    std::vector<char*> argv;
    for (auto& arg : all)
      argv.push_back(arg.data());
    argv.push_back(nullptr);
    execv(program.c_str(), argv.data());
    _exit(127);
  }
  return true;
}

// systemd reads environment.d at login, so games started in the next session
// load the Vulkan layer the core installed for this user.
void setVkcaptureEnvironment(bool enabled)
{
  const fs::path file = fs::path(configHome()) / "environment.d" / "90-shard-vkcapture.conf";
  std::error_code ec;
  if (!enabled) {
    fs::remove(file, ec);
    return;
  }
  const std::string text =
      "# Written by Shard (Settings > Capture): game capture for Vulkan and Proton games.\nOBS_VKCAPTURE=1\n";
  if (readFile(file.string()) == text)
    return;
  fs::create_directories(file.parent_path(), ec);
  std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

bool vkcaptureActive()
{
  return env("OBS_VKCAPTURE") == "1";
}

} // namespace shard::ui::platform
