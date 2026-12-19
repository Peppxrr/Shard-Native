// The Settings page. docs/UI-DESIGN.md "Settings".
//
// page.cpp has what every section shares: the draft and its bar, search, the
// columns and the section list. page_values.cpp fills the data model and
// page_actions.cpp has what the buttons do.
#pragma once

#include "app/app.h"
#include "app/pages/settings/logic.h"
#include "app/pages/settings/sources.h"
#include "runtime/runtime.h"
#include "widgets/overlays.h"
#include "widgets/suggest.h"

#include <RmlUi/Core/DataModelHandle.h>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::app::settings {

struct OptionRow {
  Rml::String value, label;
};
struct ThemeRow {
  Rml::String id, name, about, error;
  Rml::String bg0, bg1, bg3, stroke, fg, fg3, accent;
  bool chosen = false;
};
struct ThemeOptionRow {
  Rml::String key, name, about, type, value, color = "transparent", text, least, most, step;
  bool on = false;
  std::vector<OptionRow> choices;
};
struct DropRow {
  Rml::String what, why, where;
};
struct SourceRow {
  Rml::String kind, label, device, app, icon, gain, percent;
  bool enabled = true, voicemeeter = false;
  std::vector<OptionRow> devices;
};
struct ShortcutRow {
  Rml::String name, action, keys, prompt, error, seconds;
  bool capturing = false;
};
struct UpdateButtonRow {
  Rml::String label;
  bool primary = false, enabled = true, busy = false;
};
struct UpdateRow {
  Rml::String title, message, versions, downloadTitle, percentText, amount, hint, schedule;
  bool error = false, downloading = false;
  float percent = 0;
  std::vector<UpdateButtonRow> buttons;
};

class SettingsPage final : public View {
public:
  std::string source() const override { return "rml/settings.rml"; }
  void bind() override;
  void mounted() override;
  void unmounted() override;
  void paramsChanged() override;
  bool mayLeave(Leaving why, std::function<void()> leave) override;
  bool mayUnload() override { return !draft_.dirty() && !importRunning_; }

private:
  // --- page.cpp ----------------------------------------------------------------
  const contract::Settings& draft() const { return draft_.value(); }
  void edit(const std::function<void(contract::Settings&)>& change);
  // For the settings that do not wait for "Save changes".
  void applyNow(const std::function<void(contract::Settings&)>& change);
  void save(std::function<void()> then = {});
  void discard();
  // True when there is nothing to ask. Otherwise `proceed` runs once the user
  // saved or discarded the changes.
  bool askAboutChanges(std::function<void()> proceed);
  void refresh();

  bool layout();
  bool placeGroups();
  bool filterRows();
  bool followScroll();
  void showSection(const std::string& id);
  void showChosenTheme();
  void jumpToFirstMatch();
  std::vector<Rml::Element*> invalidFields();
  void checkFields();
  void commitTyping();

  // --- page_values.cpp ---------------------------------------------------------
  void registerTypes(Rml::DataModelConstructor& data);
  void bindValues(Rml::DataModelConstructor& data);
  template <class Get, class Set> void bindSetting(Rml::DataModelConstructor& data, const char* name, Get get, Set set)
  {
    data.BindFunc(
        name, [this, get](Rml::Variant& out) { out = get(draft()); },
        [this, set](const Rml::Variant& in) { edit([&](contract::Settings& s) { set(s, in); }); });
  }
  void showThemes();
  void showSources();
  void showShortcuts();
  void showStorage();
  void showPriority();
  void showUpdate();
  void showEncoders();

  // --- page_actions.cpp --------------------------------------------------------
  void bindActions(Rml::DataModelConstructor& data);
  void listen();
  void loadLists();
  void loadIcons();
  void askForIcons(std::vector<std::string> apps);

  void openColor(Rml::Element* button, const std::string& key);
  void setThemeOption(const std::string& key, shard::themes::ThemeValue value);

  void sourceEvent(Rml::Event& event);
  void openAddSource(Rml::Element* button);
  void openSourceMenu(Rml::Element* button, size_t index);
  // The list under a program field.
  void pickProgram(Rml::Element* field, size_t index);
  void openPrograms(Rml::Element* field, size_t index);
  void showPrograms();
  void enableSource(size_t index, bool on);

  void shortcutEvent(Rml::Event& event);
  void openShortcutMenu(Rml::Element* button, size_t index);
  void captureKeys(const std::string& id);
  void keysCaptured(const std::string& id, const services::HotkeyCapture& capture);
  void endCapture();

  void askCleanUp();
  void startImport(services::ImportFolder kind);
  void askPriority(bool on);
  void askAcceleration(bool on);
  void exportDiagnostics();

  // Wraps a callback so that it does nothing once the page is gone.
  template <class F> auto safe(F callback)
  {
    return [weak = std::weak_ptr<int>(alive_), callback = std::move(callback)](auto&&... args) {
      if (!weak.expired())
        callback(std::forward<decltype(args)>(args)...);
    };
  }

  Draft draft_{contract::makeDefaultSettings()};
  Rml::DataModelHandle model_;
  std::shared_ptr<int> alive_;
  Listeners early_; // on the way down: text fields keep some keys, blur does not bubble
  bool saving_ = false, invalid_ = false, linux_ = false;

  // frame
  Rml::Element *scroll_ = nullptr, *nav_ = nullptr;
  std::string section_;        // in view
  std::string pendingSection_; // to scroll to once sizes are known
  std::string pinnedSection_;  // chosen from the list, until the user scrolls
  float pinnedAt_ = 0;
  std::string query_;
  bool filterStale_ = false, nothingFound_ = false;
  struct Arrangement {
    int columns = 0;
    std::vector<Rml::Element*> cards;
    std::vector<int> places; // the column of each card
  };
  std::map<Rml::Element*, Arrangement> arrangements_; // per section
  LayerId leaveQuestion_ = 0;

  // what the rows show
  std::string themeQuery_, themeError_;
  std::vector<ThemeRow> themes_;
  std::vector<ThemeOptionRow> themeOptions_;
  std::vector<DropRow> drops_;
  std::string themeName_, themeFolder_;
  bool customThemes_ = false;

  std::vector<contract::MonitorInfo> monitorList_;
  std::vector<services::VideoEncoderInfo> encoderList_, exportEncoderList_;
  std::vector<OptionRow> monitors_, encoders_, exportEncoders_;
  std::string encoderAbout_;
  bool otherFps_ = false;

  std::vector<contract::AudioDeviceInfo> devices_;
  std::map<std::string, std::string> icons_;
  std::vector<services::ProcessInfo> running_;
  Suggestions programs_;
  bool themeShown_ = false;
  std::vector<SourceRow> sources_;
  std::optional<std::pair<size_t, std::string>> typedApp_; // while the field has the focus
  bool choosingSound_ = false;
  std::string soundError_;

  std::vector<ShortcutRow> shortcuts_;
  std::string capturing_, prompt_, captureError_, captureErrorId_, elevated_;
  std::shared_ptr<void> keyFilter_;

  std::optional<policy::StorageStatus> preview_;
  std::optional<contract::StorageSettings> previewFor_;
  std::string storageState_, storageUsed_, storageKept_, storageNotice_, storageError_, folderError_;
  bool storageLimited_ = false, canClean_ = false, cleaning_ = false;
  float storagePercent_ = 0;

  std::string importState_ = "idle", importText_, importName_, importResult_, importError_;
  std::vector<Rml::String> importErrors_;
  bool importRunning_ = false, importErrorsOpen_ = false;
  float importPercent_ = 0;

  std::string priorityState_, priorityStatus_, priorityHags_, priorityMessage_;
  bool priority_ = false, priorityReady_ = false, priorityStale_ = false;
  std::string diagnosticsSaved_, diagnosticsError_;
  bool diagnosticsBusy_ = false;

  UpdateRow update_;
  std::vector<update::UpdateAction> updateActions_; // of its buttons
  std::vector<Rml::String> updateNotes_;
};

} // namespace shard::ui::app::settings
