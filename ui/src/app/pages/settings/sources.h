// What the Settings page needs from parts of Shard that are not behind
// services(): the theme engine, the updater and the export encoders.
//
// Whoever owns such a part implements the interface and hands it over once,
// before registerSettingsPage(), because the sidebar listens to the updater
// from the start:
//
//   app::settings::provide(app::themeCatalog(engine));
//
// Until then the page lists no themes, says that updates are not available and
// asks shard-export for its encoders. Sample runs (--scenario, --screenshot)
// use made-up data from sample_sources.cpp.
//
// The rules of app_services.h apply: UI thread only, nothing blocks, callbacks
// and signals arrive on the UI thread, error texts are written for the user.
#pragma once

#include "services/app_services.h"
#include "shard/themes/theme_validation.h"
#include "update/update_view.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::app::settings {

// --- themes ------------------------------------------------------------------

// Something of a theme that has no effect or looks different, with the place in
// the file.
struct ThemeDrop {
  std::string where; // "theme.css:42"
  std::string what;  // "color-mix() in --accent-soft"
  std::string why;   // "Not supported. The default is used."
};

struct ThemeEntry {
  shard::themes::ThemeMeta meta; // id, name, author, version, description, kind, error
  // Options, their values and the drops are known for the theme in use only.
  // The values of the theme's design tokens, "--bg-0" to "#0f1011", options
  // applied. The miniature is drawn from them; missing ones fall back to the
  // Default theme.
  std::map<std::string, std::string> tokens;
  std::vector<std::pair<std::string, shard::themes::ThemeOption>> options; // key and declaration, in the order of the manifest
  shard::themes::ThemeValues values;                                       // one per option
  std::vector<ThemeDrop> drops;
};

class ThemeCatalog {
public:
  virtual ~ThemeCatalog() = default;

  // Built-in themes first, then custom ones by name. Themes that cannot be
  // used are listed with meta.error.
  virtual const std::vector<ThemeEntry>& themes() const = 0;
  virtual std::string folder() const = 0; // of the custom themes
  // False when Default takes the place of the chosen theme, for example because
  // the app did not survive showing that one.
  virtual bool shown(const std::string&) const { return true; }
  // Reads the themes folder again. `changed` follows when something differs.
  virtual void reload(services::StatusCallback done = {}) = 0;
  // Saved and applied at once. An unknown key or a value that does not fit the
  // declaration is an error.
  virtual void setOption(const std::string& themeId, const std::string& key, shard::themes::ThemeValue value,
                         services::StatusCallback done = {}) = 0;
  virtual void resetOptions(const std::string& themeId, services::StatusCallback done = {}) = 0;

  // The list, a token, an option value or an error changed.
  services::Signal<> changed;
};
// There is no select(): the page saves settings.appearance.theme, and the theme
// engine follows settings().changed like everything else that has settings.

// --- updates -----------------------------------------------------------------

// What the updater does, for the Updates group and the notice in the sidebar.
// Both show update::updateView() and updateNotice() of the state. The actions
// return at once; what becomes of them arrives through `changed`.
class UpdateSource {
public:
  virtual ~UpdateSource() = default;

  virtual const contract::UpdateState& state() const = 0;
  virtual void perform(update::UpdateAction action) = 0;
  virtual void dismiss() = 0; // no notice about this version any more
  // The place given with --update-feed, so that nobody forgets it is in use.
  virtual std::string developerFeed() const { return {}; }

  services::Signal<contract::UpdateState> changed;
};

// --- export encoders ---------------------------------------------------------

// The encoders that work on this PC, without "auto".
using ExportEncoders = std::function<void(services::Callback<std::vector<services::VideoEncoderInfo>> done)>;

// -----------------------------------------------------------------------------

struct Sources {
  std::unique_ptr<ThemeCatalog> themes;
  std::unique_ptr<UpdateSource> updates;
  ExportEncoders exportEncoders;
};

void provide(std::unique_ptr<ThemeCatalog> themes);
void provide(std::unique_ptr<UpdateSource> updates);
void provide(ExportEncoders encoders);

// For registerSettingsPage(): fills what nobody provided.
Sources& sources();
void fillSources(bool samples, const std::string& scenario);
// Before the services end.
void releaseSources();

Sources sampleSources(const std::string& scenario);
std::vector<ThemeEntry> builtInThemes();

} // namespace shard::ui::app::settings
