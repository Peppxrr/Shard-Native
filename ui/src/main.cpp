// shard: the app window.
#include "runtime/runtime.h"
#include "update/installer_hooks.h"
#include "update/update_feed.h"
#include "update/update_service.h"
#include "widgets/gallery.h"
#include "widgets/widgets.h"

#ifdef SHARD_UI_HAS_APP
#include "runtime/app_entry.h"
#endif

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>

#include <shellapi.h>
#endif

namespace {

constexpr const char* kUsage = R"(shard [options]
  --route PAGE           open PAGE, optionally with parameters: editor?clip=12
  --theme NAME           start with this theme
  --user-data DIR        keep window position and settings in DIR
  --assets DIR           read RML, RCSS, fonts and images from DIR
  --dev                  reload RML and RCSS when they change; F8 opens the RmlUi debugger.
                         Only in builds that read them from the source tree
  --no-activate          do not take the focus
  --minimized            start in the tray (used when starting with the system)
  --exit-after SECONDS   close by itself
  --uninstall            ask what to keep, then uninstall this copy of Shard
  --update-feed PLACE    look for updates in a folder or at an http address of this
                         computer instead of on GitHub, for testing them
  --check-updater        say whether this copy can update itself, then exit; needs
                         --user-data

  --screenshot FILE.png  draw one picture without opening a window, then exit
  --size WxH             its size in pixels (1280x800)
  --scale N              pixels per dp (1)
  --scenario NAME        sample data: idle, replay, recording, problems, desktop,
                         core-failed, starting or empty
  --state FILE.json      data for the pages to show
  --software             draw on the CPU: the same pixels on every machine
  --gl                   draw with OpenGL, as on Linux, instead of Direct3D
)";

struct Arguments {
  shard::ui::RuntimeOptions runtime;
  std::string route, screenshot;
  double exitAfter = 0;
  bool help = false, checkUpdater = false, uninstall = false;
};

bool parse(const std::vector<std::string>& args, Arguments& out, std::string& error)
{
  out.runtime.updateFeed = shard::update::developerFeedArgument(args);
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& name = args[i];
    if (name == "--help") {
      out.help = true;
    } else if (name == "--check-updater") {
      out.checkUpdater = true;
    } else if (name == "--uninstall") {
      out.uninstall = true;
    } else if (name.starts_with("--update-feed=")) {
      continue; // read above; the updater says why when it refuses the value
    } else if (name == "--dev") {
      out.runtime.dev = true;
    } else if (name == "--no-activate") {
      out.runtime.activate = false;
    } else if (name == "--minimized") {
      out.runtime.hidden = true;
    } else if (name == "--gl") {
      out.runtime.opengl = true;
    } else if (name == "--software") {
      out.runtime.software = true;
    } else {
      if (i + 1 >= args.size()) {
        error = "unknown option or missing value: " + name;
        return false;
      }
      const std::string& value = args[++i];
      if (name == "--route") {
        out.route = value;
      } else if (name == "--theme") {
        out.runtime.theme = value;
      } else if (name == "--user-data") {
        out.runtime.userData = value;
      } else if (name == "--assets") {
        out.runtime.assets = std::filesystem::u8path(value);
      } else if (name == "--exit-after") {
        out.exitAfter = std::atof(value.c_str());
      } else if (name == "--screenshot") {
        out.screenshot = value;
        out.runtime.offscreen = true;
      } else if (name == "--scale") {
        out.runtime.scale = static_cast<float>(std::atof(value.c_str()));
        if (!(out.runtime.scale >= 0.5f && out.runtime.scale <= 8.f)) {
          error = "--scale must be between 0.5 and 8";
          return false;
        }
      } else if (name == "--size") {
        char* end = nullptr;
        out.runtime.width = static_cast<int>(std::strtol(value.c_str(), &end, 10));
        out.runtime.height = *end == 'x' ? static_cast<int>(std::strtol(end + 1, nullptr, 10)) : 0;
        if (out.runtime.width < 1 || out.runtime.height < 1 || out.runtime.width > 16384 || out.runtime.height > 16384) {
          error = "--size must look like 1600x900";
          return false;
        }
      } else if (name == "--scenario") {
        out.runtime.fixture["scenario"] = value;
      } else if (name == "--state") {
        std::ifstream in(std::filesystem::u8path(value), std::ios::binary);
        out.runtime.fixture = in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json(nlohmann::json::value_t::discarded);
        if (out.runtime.fixture.is_discarded()) {
          error = "cannot read " + value;
          return false;
        }
      } else if (name != "--update-feed") {
        error = "unknown option: " + name;
        return false;
      }
    }
  }
  if (out.uninstall && args.size() > 1) {
    error = "--uninstall goes with no other option";
    return false;
  }
  if (out.checkUpdater && out.runtime.userData.empty()) {
    error = "--check-updater needs --user-data, so that it never opens your own data";
    return false;
  }
  return true;
}

// "page?key=value&key=value"
void open(shard::ui::Router& router, const std::string& route)
{
  const size_t query = route.find('?');
  shard::ui::Params params;
  for (size_t at = query; at != std::string::npos;) {
    const size_t next = route.find('&', at + 1);
    const std::string pair = route.substr(at + 1, next == std::string::npos ? next : next - at - 1);
    const size_t equals = pair.find('=');
    params[pair.substr(0, equals)] = equals == std::string::npos ? "" : pair.substr(equals + 1);
    at = next;
  }
  router.go(route.substr(0, query), std::move(params));
}

int run(const std::vector<std::string>& args)
{
  Arguments options;
  std::string error;
  if (!parse(args, options, error)) {
    std::fprintf(stderr, "shard: %s\n", error.c_str());
    return 2;
  }
  if (options.help) {
    std::fputs(kUsage, stdout);
    return 0;
  }

#ifdef SHARD_UI_HAS_APP
  if (options.uninstall)
    return shard::ui::uninstallApp();
  const bool starts = shard::ui::claimInstance(options.runtime, args);
#else
  constexpr bool starts = true;
#endif
  if (options.checkUpdater) {
    std::string report;
    const bool connected = shard::update::updaterConnected(report);
    std::fputs(report.c_str(), stdout);
#ifdef SHARD_UI_HAS_APP
    shard::ui::releaseApp();
#endif
    return starts && connected ? 0 : 3;
  }
  if (!starts)
    return 0;
  const auto runtime = shard::ui::Runtime::create(options.runtime, error);
  if (!runtime) {
    std::fprintf(stderr, "shard: %s\n", error.c_str());
    return 1;
  }
  shard::ui::registerWidgets(*runtime);
#ifdef SHARD_UI_HAS_APP
  struct AppGuard {
    ~AppGuard() { shard::ui::releaseApp(); }
  } appGuard;
  if (!shard::ui::registerApp(*runtime))
    return 0;
#endif
  shard::ui::registerGallery(*runtime);
  if (!runtime->document()) {
    std::fprintf(stderr, "shard: no shell\n");
    return 1;
  }
  if (!options.route.empty()) {
    if (!runtime->router().has(options.route.substr(0, options.route.find('?')))) {
      std::fprintf(stderr, "shard: no page called %s\n", options.route.c_str());
      return 2;
    }
    open(runtime->router(), options.route);
  }

  if (options.runtime.offscreen) {
    if (!runtime->screenshot(options.screenshot, error)) {
      std::fprintf(stderr, "shard: %s\n", error.c_str());
      return 1;
    }
    return 0;
  }
  if (options.exitAfter > 0)
    shard::ui::runtime::after(options.exitAfter, [&] { runtime->quit(); });
  return runtime->run();
}

} // namespace

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
  // The installer starts this program to run its hooks; they come first.
  shard::update::runInstallerHooks();
  // A windowed program has no console of its own. Borrow the one it was started
  // from, unless the output already goes to a file or pipe.
  if (!GetStdHandle(STD_ERROR_HANDLE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
  }
  int count = 0;
  wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &count);
  std::vector<std::string> args;
  for (int i = 1; i < count; ++i) {
    const auto text = std::filesystem::path(wide[i]).u8string();
    args.emplace_back(text.begin(), text.end());
  }
  LocalFree(wide);
  return run(args);
}
#else
int main(int argc, char** argv)
{
  shard::update::runInstallerHooks();
  return run(std::vector<std::string>(argv + 1, argv + argc));
}
#endif
