// The themes as the rest of the app sees them: which there are, which one is
// shown, its options, and what of it could not be shown. Belongs to the UI
// thread. docs/THEMES.md explains themes to their authors.
#pragma once

#include "runtime/runtime.h"
#include "services/async.h"
#include "themes/remote/remote_files.h"
#include "themes/theme_files.h"
#include "themes/theme_store.h"
#include "themes/translator.h"
#include "themes/tree_watcher.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace shard::ui::themes {

struct ThemeEngineOptions {
  std::filesystem::path themesDir; // empty: built-in themes only
  // For prepared pictures and files from the web. Empty: a temporary folder
  // that is deleted at the end.
  std::filesystem::path cacheDir;
  std::string appVersion;
  std::unique_ptr<HttpsTransport> transport; // null: themes get nothing from the web
  std::function<void(const std::string& id)> save; // keeps the choice of select()
};

struct ThemeEntry {
  ThemeMeta meta; // `error` is set if it cannot be used
  // "--bg-0" -> "#0f1011" and so on, for a miniature of the theme.
  css::Variables variables;
};

class ThemeEngine {
public:
  ThemeEngine(Runtime& runtime, ThemeEngineOptions options);
  ~ThemeEngine();
  ThemeEngine(const ThemeEngine&) = delete;
  ThemeEngine& operator=(const ThemeEngine&) = delete;

  // Built-in themes first, then the user's by name. Reads the Themes folder the
  // first time and after it changed.
  const std::vector<ThemeEntry>& list();

  // The theme that is shown. Default when the app did not survive showing another
  // one the last time, until that one is asked for again.
  const ThemeDocument& active() const { return active_; }
  // What of it looks different in this app.
  const std::vector<ThemeNote>& notes() const { return notes_; }
  // Why the last change did not work, or why custom.css was left out; empty if
  // all went well. For the user.
  const std::string& error() const { return error_; }
  // Its variables by name, "--bg-0" -> "#0f1011".
  const css::Variables& variables() const { return variables_; }
  // Files from the web are still on their way. The theme is shown without them.
  bool loading() const { return loading_; }

  // Shows a theme. If it is broken the current one stays, and error() says why.
  // With `fallback` the Default theme takes its place, as when the app starts;
  // also for a theme the app did not survive the last time.
  bool show(const std::string& id, bool fallback = false);
  // The user's choice: show() and keep it for the next start. If it is broken, it
  // is kept as soon as it works.
  bool select(const std::string& id);
  // Option values of the shown theme, as {"accent": "#85dcc4"}. They apply at
  // once; what is missing gets its default, so {} resets all.
  void setOptions(const nlohmann::json& values);
  // Reads everything again, as after a change in the Themes folder.
  void reload();
  // The folder for the user to put themes in, created if needed. UTF-8.
  std::string folder() const;

  services::Signal<> changed; // any of the above

private:
  // A theme or a sheet of the user while it is prepared and drawn for the first
  // time. It is written down, so that the next start knows what ended this one.
  struct Trial {
    std::string theme;
    bool customSheet = false;
  };
  void begin(const Trial& trial);
  void end();
  void watchFrames(Trial trial);
  bool refuse(const std::string& id);

  // All of these throw if the theme cannot be used.
  ThemeDocument read(const std::string& id) const;
  void apply(ThemeDocument document, bool sameFiles, bool withCustomSheet);
  // apply() with the user's own sheet, or without it if that is what is broken.
  void present(const ThemeDocument& document, bool sameFiles);
  TranslatorInput sources(const ThemeDocument& document, bool withCustomSheet) const;
  Translation translate(const ThemeDocument& document, ThemeAssets& files, bool withCustomSheet) const;
  std::string shell(const ThemeDocument& document, ThemeFiles& files, std::vector<ThemeNote>& notes) const;

  std::unique_ptr<ThemeFiles> newFiles();
  void download();
  void saveOptions();

  Runtime& runtime_;
  ThemeEngineOptions options_;
  bool temporary_ = false;
  std::unique_ptr<ThemeStore> store_;
  std::shared_ptr<RemoteFiles> remote_; // shared with a download in progress
  std::unique_ptr<TreeWatcher> watcher_;

  std::string wanted_ = "default"; // what show() was last asked for, even if it is broken
  bool unsaved_ = false;           // by select(), and it did not work yet
  ThemeDocument active_;
  std::unique_ptr<ThemeFiles> files_; // of the shown theme
  css::Variables variables_;
  int revision_ = 0;
  std::vector<ThemeNote> notes_;
  std::string error_;
  std::optional<Trial> crashed_; // what the last start of the app did not survive
  bool safe_ = false;            // Default is shown because of that
  std::shared_ptr<void> frames_;
  std::vector<ThemeEntry> list_;
  bool listed_ = false;

  bool loading_ = false;
  std::map<std::string, std::string> asked_; // address -> why it failed or nothing, for the shown theme
  RemoteBudget budget_;                      // what is left of it for the shown theme
  runtime::Job download_;
  runtime::TimerId saving_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace shard::ui::themes
