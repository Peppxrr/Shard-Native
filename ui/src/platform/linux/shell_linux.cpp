// The desktop's own helpers: file dialogs through zenity or kdialog, files and
// links through xdg-open, the file manager over D-Bus, the trash through gio
// (or the home trash directly), the clipboard through wl-copy or xclip.
#include "platform/shell.h"

#include <systemd/sd-bus.h>

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace shard::ui::platform {

namespace {

namespace fs = std::filesystem;

std::string env(const char* name)
{
  const char* value = std::getenv(name);
  return value ? value : "";
}

bool hasProgram(const std::string& name)
{
  const std::string path = env("PATH");
  for (size_t start = 0; start <= path.size();) {
    const size_t end = std::min(path.find(':', start), path.size());
    std::error_code ec;
    if (end > start && fs::exists(fs::path(path.substr(start, end - start)) / name, ec))
      return true;
    start = end + 1;
  }
  return false;
}

struct Run {
  int code = -1;
  std::string output;
};

// Runs a program and waits for it. `input` goes to its standard input.
// `running` holds its pid meanwhile, so it can be ended from another thread.
// Without `output` the program writes to /dev/null: one that leaves a helper
// in the background would otherwise keep the pipe open for good.
Run run(std::vector<std::string> args, const std::string& input = {}, std::atomic<pid_t>* running = nullptr,
        bool output = true)
{
  int in[2], out[2];
  if (pipe2(in, O_CLOEXEC) != 0)
    return {};
  if (pipe2(out, O_CLOEXEC) != 0) {
    close(in[0]);
    close(in[1]);
    return {};
  }
  const pid_t child = fork();
  if (child == 0) {
    dup2(in[0], 0);
    if (output) {
      dup2(out[1], 1);
    } else if (const int nowhere = open("/dev/null", O_WRONLY); nowhere >= 0) {
      dup2(nowhere, 1);
      dup2(nowhere, 2);
    }
    std::vector<char*> argv;
    for (auto& arg : args)
      argv.push_back(arg.data());
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    _exit(127);
  }
  close(in[0]);
  close(out[1]);
  Run result;
  if (child > 0) {
    if (running)
      *running = child;
    signal(SIGPIPE, SIG_IGN);
    if (!input.empty())
      [[maybe_unused]] const auto written = write(in[1], input.data(), input.size());
    close(in[1]);
    in[1] = -1;
    char buffer[4096];
    for (ssize_t got; (got = read(out[0], buffer, sizeof(buffer))) > 0;)
      result.output.append(buffer, static_cast<size_t>(got));
    int status = 0;
    waitpid(child, &status, 0);
    if (running)
      *running = 0;
    result.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }
  if (in[1] >= 0)
    close(in[1]);
  close(out[0]);
  return result;
}

// Started and left alone: the program outlives the app.
void launch(std::vector<std::string> args)
{
  const pid_t child = fork();
  if (child == 0) {
    if (fork() == 0) {
      setsid();
      std::vector<char*> argv;
      for (auto& arg : args)
        argv.push_back(arg.data());
      argv.push_back(nullptr);
      execvp(argv[0], argv.data());
    }
    _exit(0);
  }
  if (child > 0)
    waitpid(child, nullptr, 0);
}

std::string fileUri(const std::string& path)
{
  static const char* hex = "0123456789ABCDEF";
  std::string uri = "file://";
  for (const unsigned char c : fs::absolute(path).string()) {
    if (std::isalnum(c) || std::string("/-._~").find(static_cast<char>(c)) != std::string::npos) {
      uri += static_cast<char>(c);
    } else {
      uri += '%';
      uri += hex[c >> 4];
      uri += hex[c & 15];
    }
  }
  return uri;
}

bool kde()
{
  return env("XDG_CURRENT_DESKTOP").find("KDE") != std::string::npos;
}

// The FreeDesktop trash in the user's home, for files on the same drive.
bool homeTrash(const fs::path& file)
{
  const std::string data = env("XDG_DATA_HOME");
  const fs::path trash = data.empty() ? fs::path(env("HOME")) / ".local/share/Trash" : fs::path(data) / "Trash";
  std::error_code ec;
  fs::create_directories(trash / "files", ec);
  fs::create_directories(trash / "info", ec);
  std::string name = file.filename().string();
  for (int i = 2; fs::exists(trash / "files" / name, ec) || fs::exists(trash / "info" / (name + ".trashinfo"), ec); ++i)
    name = file.stem().string() + "." + std::to_string(i) + file.extension().string();
  char stamp[32];
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &local);
  {
    std::ofstream info(trash / "info" / (name + ".trashinfo"));
    info << "[Trash Info]\nPath=" << fileUri(file.string()).substr(7) << "\nDeletionDate=" << stamp << "\n";
  }
  fs::rename(file, trash / "files" / name, ec);
  if (ec)
    fs::remove(trash / "info" / (name + ".trashinfo"), ec);
  return !ec;
}

class LinuxShell final : public Shell {
public:
  void setOwner(void*) override {}

  std::optional<std::string> pick(const PickRequest& request) override
  {
    std::vector<std::string> args;
    const std::string start = request.folder.empty() ? env("HOME") : request.folder;
    if (kde() && hasProgram("kdialog")) {
      args = {"kdialog", "--title", request.title};
      if (request.kind == PickRequest::Kind::Folder) {
        args.insert(args.end(), {"--getexistingdirectory", start});
      } else {
        std::string filter;
        for (const auto& f : request.filters) {
          filter += filter.empty() ? "" : "|";
          for (const auto& extension : f.extensions)
            filter += "*." + extension + " ";
          filter += "|" + f.name;
        }
        args.push_back(request.kind == PickRequest::Kind::SaveFile ? "--getsavefilename" : "--getopenfilename");
        args.push_back(request.kind == PickRequest::Kind::SaveFile ? (fs::path(start) / request.fileName).string() : start);
        if (!filter.empty())
          args.push_back(filter);
      }
    } else if (hasProgram("zenity")) {
      args = {"zenity", "--file-selection", "--title=" + request.title};
      if (request.kind == PickRequest::Kind::Folder)
        args.push_back("--directory");
      if (request.kind == PickRequest::Kind::SaveFile)
        args.insert(args.end(), {"--save", "--confirm-overwrite"});
      args.push_back("--filename=" + (fs::path(start) / request.fileName).string() +
                     (request.fileName.empty() ? "/" : ""));
      for (const auto& f : request.filters) {
        std::string filter = "--file-filter=" + f.name + " |";
        for (const auto& extension : f.extensions)
          filter += " *." + extension;
        args.push_back(filter);
      }
    } else {
      throw std::runtime_error("No file dialog found. Install zenity or kdialog.");
    }
    const Run result = run(args, {}, &dialog_);
    std::string path = result.output;
    while (!path.empty() && (path.back() == '\n' || path.back() == '\r'))
      path.pop_back();
    if (result.code != 0 || path.empty())
      return std::nullopt;
    return path;
  }

  void cancelPick() override
  {
    if (const pid_t dialog = dialog_.load(); dialog > 0)
      kill(dialog, SIGTERM); // our own child
  }

  void reveal(const std::string& path) override
  {
    // The file manager selects the file when it offers the interface.
    sd_bus* bus = nullptr;
    bool shown = false;
    if (sd_bus_open_user(&bus) >= 0) {
      sd_bus_message* call = nullptr;
      const std::string uri = fileUri(path);
      if (sd_bus_message_new_method_call(bus, &call, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                                         "org.freedesktop.FileManager1", "ShowItems") >= 0 &&
          sd_bus_message_append(call, "as", 1, uri.c_str()) >= 0 && sd_bus_message_append(call, "s", "") >= 0)
        shown = sd_bus_call(bus, call, 3 * 1000 * 1000, nullptr, nullptr) >= 0;
      sd_bus_message_unref(call);
      sd_bus_flush_close_unref(bus);
    }
    if (!shown)
      openPath(fs::path(path).parent_path().string());
  }

  void openPath(const std::string& path) override { launch({"xdg-open", path}); }

  void openUrl(const std::string& url) override
  {
    if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0)
      throw std::runtime_error("Only web links can be opened");
    launch({"xdg-open", url});
  }

  void recycle(const std::string& path) override
  {
    if (hasProgram("gio") && run({"gio", "trash", path}).code == 0)
      return;
    if (homeTrash(path))
      return;
    std::error_code ec;
    if (!fs::remove(path, ec) || ec)
      throw std::runtime_error(ec ? ec.message() : "The file could not be deleted");
  }

  void copyText(const std::string& text) override { copy("text/plain;charset=utf-8", text); }

  void copyFile(const std::string& path) override { copy("text/uri-list", fileUri(path) + "\r\n"); }

  bool drag(const std::string&, const media::Image&) override { return false; }

private:
  // The helpers stay in the background and serve the clipboard until something
  // else is copied.
  static void copy(const std::string& type, const std::string& data)
  {
    Run result;
    if (!env("WAYLAND_DISPLAY").empty() && hasProgram("wl-copy"))
      result = run({"wl-copy", "--type", type}, data, nullptr, false);
    else if (hasProgram("xclip"))
      result = run({"xclip", "-selection", "clipboard", "-t", type, "-i"}, data, nullptr, false);
    else
      throw std::runtime_error("No clipboard helper found. Install wl-clipboard or xclip.");
    if (result.code != 0)
      throw std::runtime_error("The clipboard did not take the data");
  }

  std::atomic<pid_t> dialog_{0};
};

} // namespace

std::unique_ptr<Shell> createShell()
{
  return std::make_unique<LinuxShell>();
}

} // namespace shard::ui::platform
