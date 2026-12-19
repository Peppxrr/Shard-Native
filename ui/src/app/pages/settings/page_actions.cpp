// What the buttons and lists of the Settings page do.
#include "app/pages/settings/page.h"

#include "app/clean_up.h"
#include "app/format.h"
#include "app/pages/settings/color_picker.h"
#include "services/text.h"
#include "widgets/control.h"
#include "widgets/dialog.h"
#include "widgets/menu.h"
#include "widgets/toast.h"

#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>

namespace shard::ui::app::settings {

namespace {

// The part of a row an event is about, and the row's place in its list.
struct Field {
  Rml::Element* element = nullptr;
  std::string name;
  size_t index = 0;
};
Field fieldOf(Rml::Event& event)
{
  Field field;
  for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode()) {
    if (!field.element && e->HasAttribute("data-field")) {
      field.element = e;
      field.name = e->GetAttribute<Rml::String>("data-field", "");
    }
    if (e->HasAttribute("data-index")) {
      field.index = static_cast<size_t>(e->GetAttribute("data-index", 0));
      return field.element ? field : Field{};
    }
  }
  return {};
}

std::string valueIn(Rml::Event& event) { return event.GetParameter<Rml::String>("value", ""); }

std::string several(int count, const char* one, const char* many) { return std::to_string(count) + " " + (count == 1 ? one : many); }

} // namespace

void SettingsPage::bindActions(Rml::DataModelConstructor& data)
{
  const auto action = [&](const char* name, std::function<void(const Rml::VariantList&)> run) {
    data.BindEventCallback(name, [run = std::move(run)](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) { run(arguments); });
  };
  action("save", [this](const auto&) { save(); });
  action("discard", [this](const auto&) { discard(); });

  const auto themeDone = [this] {
    return safe([this](services::Status status) {
      themeError_ = status ? "" : status.error();
      refresh();
    });
  };
  action("choose_theme", [this, themeDone](const auto& a) {
    const auto id = a.at(0).template Get<Rml::String>();
    if (id != draft().appearance.theme)
      applyNow([&](contract::Settings& s) { s.appearance.theme = id; });
    else if (!sources().themes->shown(id))
      sources().themes->reload(themeDone()); // tries it again
  });
  action("reset_theme", [this, themeDone](const auto&) { sources().themes->resetOptions(draft().appearance.theme, themeDone()); });
  action("reload_themes", [themeDone](const auto&) { sources().themes->reload(themeDone()); });
  action("open_themes", [this, themeDone](const auto&) { services().system().openFolder(themeFolder_, themeDone()); });

  action("play_sound", [this](const auto&) {
    services().sounds().preview(draft().app.clipSoundPath, std::clamp(draft().app.clipSoundVolume, 0.0, 1.0), safe([this](services::Status status) {
      soundError_ = status ? "" : "Shard could not play this sound. Choose another file.";
      refresh();
    }));
  });
  action("default_sound", [this](const auto&) {
    soundError_.clear();
    edit([](contract::Settings& s) { s.app.clipSoundPath.clear(); });
  });
  action("pick_sound", [this](const auto&) {
    services().settings().pickClipSound(safe([this](services::Result<std::string> picked) {
      soundError_ = picked ? "" : picked.error();
      edit([&](contract::Settings& s) {
        if (picked && !picked->empty())
          s.app.clipSoundPath = picked.value();
      });
    }));
  });

  action("add_shortcut", [this](const auto&) {
    edit([](contract::Settings& s) { s.hotkeys.push_back(newShortcut()); });
    captureKeys(draft().hotkeys.back().id);
  });

  action("default_folder", [this](const auto&) {
    folderError_.clear();
    edit([](contract::Settings& s) { s.storage.clipsDir.clear(); });
  });
  action("pick_folder", [this](const auto&) {
    services().settings().pickClipsFolder(safe([this](services::Result<std::string> picked) {
      folderError_ = picked ? "" : picked.error();
      edit([&](contract::Settings& s) {
        if (picked && !picked->empty())
          s.storage.clipsDir = picked.value();
      });
    }));
  });
  action("clean_up", [this](const auto&) { askCleanUp(); });
  action("import_clips", [this](const auto&) { startImport(services::ImportFolder::MedalClips); });
  action("import_edits", [this](const auto&) { startImport(services::ImportFolder::MedalEditorExports); });
  action("cancel_import", [](const auto&) { services().library().cancelImport(); });
  action("toggle_import_errors", [this](const auto&) {
    importErrorsOpen_ = !importErrorsOpen_;
    refresh();
  });

  action("priority_again", [this](const auto&) { askPriority(true); });
  action("export_diagnostics", [this](const auto&) { exportDiagnostics(); });
  action("update", [this](const auto& a) {
    const auto index = a.at(0).template Get<int>();
    if (index < 0 || static_cast<size_t>(index) >= updateActions_.size())
      return;
    // Installing restarts Shard, which would take unsaved changes with it.
    const update::UpdateAction chosen = updateActions_[static_cast<size_t>(index)];
    const auto go = [chosen] { sources().updates->perform(chosen); };
    if (chosen != update::UpdateAction::Install || askAboutChanges(go))
      go();
  });
}

void SettingsPage::listen()
{
  // Switches that ask first, or that do not wait for "Save changes". They show
  // what is true, not what was clicked.
  const auto ask = [this](const std::string& selector, std::function<void(bool)> then) {
    on(selector, "change", [then = std::move(then)](Rml::Event& event) {
      Rml::Element* control = event.GetCurrentElement();
      const bool wanted = isChecked(control);
      setChecked(control, !wanted);
      then(wanted);
    });
  };
  ask("#set-startup", [this](bool on) { applyNow([on](contract::Settings& s) { s.app.startWithWindows = on; }); });
  ask("#set-acceleration", [this](bool on) { askAcceleration(on); });
  ask("#set-priority", [this](bool on) { askPriority(on); });

  on("#set-sound-volume", "dblclick", [this](Rml::Event&) { edit([](contract::Settings& s) { s.app.clipSoundVolume = 1; }); });

  // Theme options
  Rml::Element* options = find("#theme-options");
  on(options, "change", [this](Rml::Event& event) {
    const std::string key = event.GetTargetElement()->GetAttribute<Rml::String>("data-option", "");
    for (const ThemeOptionRow& row : themeOptions_)
      if (row.key == key && !key.empty()) {
        using shard::themes::ThemeValue;
        setThemeOption(key, row.type == "boolean" ? ThemeValue::boolean(isChecked(event.GetTargetElement()))
                            : row.type == "range" ? ThemeValue::num(event.GetParameter<double>("value", 0))
                                                  : ThemeValue::str(valueIn(event)));
        return;
      }
  });
  on(options, "click", [this](Rml::Event& event) {
    for (Rml::Element* e = event.GetTargetElement(); e && e != event.GetCurrentElement(); e = e->GetParentNode())
      if (const auto key = e->GetAttribute<Rml::String>("data-color", ""); !key.empty())
        return openColor(e, key);
  });

  // Audio sources
  Rml::Element* list = find("#sources");
  for (const char* name : {"change", "click", "dblclick"})
    on(list, name, [this](Rml::Event& event) { sourceEvent(event); });
  early_.add(list, "blur", [this](Rml::Event&) { // blur does not bubble
    if (programs_.holdsPointer())
      return;
    programs_.close();
    commitTyping();
  }, true);
  early_.add(list, "keydown", [this](Rml::Event& event) {
    const Field field = fieldOf(event);
    if (field.name == "app" && chordOf(event).key == Rml::Input::KI_DOWN && !programs_.isOpen() && field.index < draft().audioSources.size())
      pickProgram(field.element, field.index);
  }, true);
  on("#add-source", "click", [this](Rml::Event& event) { openAddSource(event.GetCurrentElement()); });

  // Shortcuts
  Rml::Element* keys = find("#shortcuts");
  for (const char* name : {"change", "click"})
    on(keys, name, [this](Rml::Event& event) { shortcutEvent(event); });
  // A click anywhere else ends reading keys.
  on(root(), "mousedown", [this](Rml::Event& event) {
    if (capturing_.empty())
      return;
    for (Rml::Element* e = event.GetTargetElement(); e; e = e->GetParentNode())
      if (e->GetAttribute<Rml::String>("data-field", "") == "keys")
        return;
    endCapture();
  });
}

void SettingsPage::loadLists()
{
  auto& capture = services().capture();
  capture.listMonitors(safe([this](services::Result<std::vector<contract::MonitorInfo>> result) {
    if (result)
      monitorList_ = result.value();
    refresh();
  }));
  capture.listVideoEncoders(safe([this](services::Result<std::vector<services::VideoEncoderInfo>> result) {
    if (result)
      encoderList_ = result.value();
    refresh();
  }));
  capture.listAudioDevices(safe([this](services::Result<std::vector<contract::AudioDeviceInfo>> result) {
    if (result)
      devices_ = result.value();
    refresh();
  }));
  sources().exportEncoders(safe([this](services::Result<std::vector<services::VideoEncoderInfo>> result) {
    if (result)
      exportEncoderList_ = result.value();
    refresh();
  }));
  loadIcons();
}

void SettingsPage::loadIcons()
{
  std::vector<std::string> apps;
  for (const auto& source : draft().audioSources)
    if (source.kind == "process")
      apps.push_back(sourceApp(source));
  askForIcons(std::move(apps));
}

void SettingsPage::askForIcons(std::vector<std::string> apps)
{
  std::erase_if(apps, [this](const std::string& app) { return app.empty() || !icons_.try_emplace(app).second; }); // each one once
  if (apps.empty())
    return;
  services().games().appIcons(std::move(apps), safe([this](services::Result<std::map<std::string, std::string>> result) {
    if (!result)
      return;
    for (const auto& [app, icon] : result.value())
      icons_[app] = icon;
    showPrograms();
    refresh();
  }));
}

// --- themes ------------------------------------------------------------------

void SettingsPage::setThemeOption(const std::string& key, shard::themes::ThemeValue value)
{
  sources().themes->setOption(draft().appearance.theme, key, std::move(value), safe([this](services::Status status) {
    if (status && themeError_.empty())
      return;
    themeError_ = status ? "" : status.error();
    refresh();
  }));
}

void SettingsPage::openColor(Rml::Element* button, const std::string& key)
{
  for (const ThemeOptionRow& row : themeOptions_)
    if (row.key == key)
      return openColorPicker(button, row.value, safe([this, key](const std::string& hex) { setThemeOption(key, shard::themes::ThemeValue::str(hex)); }));
}

// --- audio sources -----------------------------------------------------------

void SettingsPage::sourceEvent(Rml::Event& event)
{
  const Field field = fieldOf(event);
  if (!field.element || field.index >= draft().audioSources.size())
    return;
  const size_t index = field.index;
  const auto change = [&](const std::function<void(contract::AudioSourceConfig&)>& apply) { edit([&](contract::Settings& s) { apply(s.audioSources[index]); }); };

  if (event == Rml::EventId::Change) {
    if (field.name == "device") {
      const std::string id = valueIn(event);
      change([&](contract::AudioSourceConfig& source) {
        source.id = source.name = id;
        for (const auto& device : devices_)
          if (device.id == id && device.isInput == (source.kind == "input"))
            source.name = device.name;
      });
    } else if (field.name == "gain") {
      change([&](contract::AudioSourceConfig& source) { source.gain = event.GetParameter<double>("value", 1); });
    } else if (field.name == "enabled") {
      enableSource(index, isChecked(field.element));
    } else if (field.name == "app" && event.GetParameter("linebreak", false)) {
      commitTyping();
    } else if (field.name == "app") {
      typedApp_ = {index, valueIn(event)};
      if (!programs_.isOpen())
        openPrograms(field.element, index);
      programs_.filter(typedApp_->second);
      change([&](contract::AudioSourceConfig& source) { setSourceApp(source, typedApp_->second, !linux_); });
    }
  } else if (event == Rml::EventId::Dblclick) {
    if (field.name == "gain")
      change([](contract::AudioSourceConfig& source) { source.gain = 1; });
  } else if (event == Rml::EventId::Click) {
    if (field.name == "more")
      openSourceMenu(field.element, index);
    else if (field.name == "app" && !programs_.isOpen())
      pickProgram(field.element, index);
    else if (field.name == "pick" && programs_.isOpen()) {
      programs_.close();
      commitTyping();
    } else if (field.name == "pick")
      pickProgram(field.element->GetParentNode()->QuerySelector("[data-field=\"app\"]"), index);
  }
}

// Typing replaces the program and searches.
void SettingsPage::pickProgram(Rml::Element* field, size_t index)
{
  auto* input = rmlui_dynamic_cast<Rml::ElementFormControlInput*>(field);
  if (!input)
    return;
  input->Focus();
  input->Select();
  openPrograms(input, index);
}

// The typed program name turns into the stored one when the field is left.
void SettingsPage::commitTyping()
{
  if (!typedApp_)
    return;
  typedApp_.reset();
  loadIcons();
  refresh();
}

// As in the old app this does not wait for "Save changes": it is the mute
// button of a running recording. The other edits of the list go along.
void SettingsPage::enableSource(size_t index, bool on)
{
  edit([&](contract::Settings& s) { s.audioSources[index].enabled = on; });
  applyNow([list = draft().audioSources](contract::Settings& s) { s.audioSources = list; });
}

void SettingsPage::openAddSource(Rml::Element* button)
{
  std::vector<MenuItem> items;
  for (const std::string kind : {"output", "input", "process"}) {
    MenuItem item;
    item.label = sourceLabel(kind);
    item.icon = kind == "input" ? "mic" : kind == "process" ? "box" : "volume-2";
    item.disabled = !newSource(draft().audioSources, kind, devices_);
    item.action = safe([this, kind] {
      edit([&](contract::Settings& s) {
        if (auto source = newSource(s.audioSources, kind, devices_))
          s.audioSources.push_back(std::move(*source));
      });
    });
    items.push_back(std::move(item));
  }
  openMenu({.anchor = button, .align = Align::End}, std::move(items));
}

void SettingsPage::openSourceMenu(Rml::Element* button, size_t index)
{
  const size_t count = draft().audioSources.size();
  const auto change = [this](std::function<void(std::vector<contract::AudioSourceConfig>&)> apply) {
    return safe([this, apply = std::move(apply)] {
      typedApp_.reset();
      edit([&](contract::Settings& s) { apply(s.audioSources); });
    });
  };
  openMenu({.anchor = button, .align = Align::End},
           {{.label = "Move up", .disabled = index == 0, .action = change([index](auto& list) { moveItem(list, index, -1); })},
            {.label = "Move down", .disabled = index + 1 >= count, .action = change([index](auto& list) { moveItem(list, index, 1); })},
            MenuItem::line(),
            {.label = "Remove", .danger = true, .action = change([index](auto& list) {
               if (index < list.size())
                 list.erase(list.begin() + static_cast<std::ptrdiff_t>(index));
             })}});
}

void SettingsPage::openPrograms(Rml::Element* field, size_t index)
{
  programs_.open({.field = field,
                  .anchor = field->GetParentNode(),
                  .label = "Running programs",
                  .current = sourceApp(draft().audioSources[index]),
                  .valueOf = [this](const std::string& typed) { return normalizeApp(typed, !linux_); },
                  .chosen = safe([this, index](const std::string& exe) {
                    typedApp_.reset();
                    edit([&](contract::Settings& s) {
                      if (index < s.audioSources.size())
                        setSourceApp(s.audioSources[index], exe, !linux_);
                    });
                    loadIcons();
                  })});
  programs_.setMessage("Loading programs");
  services().capture().listProcesses(safe([this](services::Result<std::vector<services::ProcessInfo>> result) {
    if (!programs_.isOpen())
      return;
    running_ = result ? services::distinctPrograms(result.value()) : std::vector<services::ProcessInfo>{};
    programs_.setMessage(result ? "No programs are running" : result.error());
    showPrograms();
    std::vector<std::string> names;
    for (const services::ProcessInfo& process : running_)
      names.push_back(process.exe);
    askForIcons(std::move(names));
  }));
}

void SettingsPage::showPrograms()
{
  if (!programs_.isOpen())
    return;
  std::vector<Suggestion> items;
  for (const services::ProcessInfo& process : running_) {
    const auto icon = icons_.find(process.exe);
    items.push_back({.value = process.exe, .detail = process.title, .picture = icon == icons_.end() ? "" : icon->second});
  }
  programs_.setItems(std::move(items));
}

// --- shortcuts ---------------------------------------------------------------

void SettingsPage::shortcutEvent(Rml::Event& event)
{
  const Field field = fieldOf(event);
  if (!field.element || field.index >= draft().hotkeys.size())
    return;
  const auto change = [&](const std::function<void(contract::HotkeyEntry&)>& apply) { edit([&](contract::Settings& s) { apply(s.hotkeys[field.index]); }); };
  if (event == Rml::EventId::Change) {
    if (field.name == "name")
      change([&](contract::HotkeyEntry& hotkey) { hotkey.label = valueIn(event); });
    else if (field.name == "action")
      change([&](contract::HotkeyEntry& hotkey) { hotkey.action = valueIn(event); });
    else if (field.name == "length")
      change([&](contract::HotkeyEntry& hotkey) { setClipSeconds(hotkey, event.GetParameter<double>("value", 60)); });
  } else if (field.name == "keys") {
    const std::string id = draft().hotkeys[field.index].id;
    if (capturing_ == id)
      endCapture();
    else
      captureKeys(id);
  } else if (field.name == "more") {
    openShortcutMenu(field.element, field.index);
  }
}

void SettingsPage::openShortcutMenu(Rml::Element* button, size_t index)
{
  endCapture();
  const size_t count = draft().hotkeys.size();
  const auto change = [this](std::function<void(std::vector<contract::HotkeyEntry>&)> apply) {
    return safe([this, apply = std::move(apply)] { edit([&](contract::Settings& s) { apply(s.hotkeys); }); });
  };
  openMenu({.anchor = button, .align = Align::End},
           {{.label = "Move up", .disabled = index == 0, .action = change([index](auto& list) { moveItem(list, index, -1); })},
            {.label = "Move down", .disabled = index + 1 >= count, .action = change([index](auto& list) { moveItem(list, index, 1); })},
            {.label = "Clear keys", .disabled = draft().hotkeys[index].accelerator.empty(), .action = change([index](auto& list) {
               if (index < list.size())
                 list[index].accelerator.clear();
             })},
            MenuItem::line(),
            {.label = "Remove", .danger = true, .action = change([index](auto& list) {
               if (index < list.size())
                 list.erase(list.begin() + static_cast<std::ptrdiff_t>(index));
             })}});
}

void SettingsPage::captureKeys(const std::string& id)
{
  endCapture();
  capturing_ = captureErrorId_ = id;
  captureError_.clear();
  prompt_.clear();
  // The keys belong to the new shortcut, not to this page. On Linux the window
  // has to pass them on, since nothing else sees the keyboard there.
  keyFilter_ = runtime().onKey([this](const Rml::Event& event) {
    const KeyChord chord = chordOf(event);
    const auto held = [&](int modifier) { return (chord.modifiers & modifier) != 0; };
    if (linux_)
      services().hotkeys().windowKey({.vk = windowsKey(chord.key),
                                      .ctrl = held(Rml::Input::KM_CTRL),
                                      .alt = held(Rml::Input::KM_ALT),
                                      .shift = held(Rml::Input::KM_SHIFT),
                                      .meta = held(Rml::Input::KM_META)});
    else if (chord.key == Rml::Input::KI_ESCAPE)
      services().hotkeys().cancelCapture();
    return true;
  });
  services().hotkeys().beginCapture(safe([this, id](const services::HotkeyCapture& capture) { keysCaptured(id, capture); }));
  showShortcuts();
}

void SettingsPage::keysCaptured(const std::string& id, const services::HotkeyCapture& capture)
{
  using Kind = services::HotkeyCapture::Kind;
  if (capturing_ != id)
    return;
  captureError_ = capture.error;
  if (capture.kind == Kind::Pressing || capture.kind == Kind::Rejected) {
    prompt_ = capture.accelerator;
    return showShortcuts();
  }
  capturing_.clear();
  // This can run inside the key filter itself.
  runtime::post([filter = std::exchange(keyFilter_, nullptr)] {});
  if (capture.kind != Kind::Captured)
    return showShortcuts();
  const std::string other = services().hotkeys().conflict(draft().hotkeys, capture.accelerator, id);
  if (!other.empty()) {
    captureError_ = capture.accelerator + " is already used by \"" + other + "\".";
    return showShortcuts();
  }
  edit([&](contract::Settings& s) {
    for (contract::HotkeyEntry& hotkey : s.hotkeys)
      if (hotkey.id == id)
        hotkey.accelerator = capture.accelerator;
  });
}

void SettingsPage::endCapture()
{
  if (!capturing_.empty())
    services().hotkeys().cancelCapture(); // reports back through keysCaptured()
}

// --- storage -----------------------------------------------------------------

void SettingsPage::askCleanUp()
{
  app::askCleanUp(root(), safe([this](bool running, const std::string& error) {
    cleaning_ = running;
    storageError_ = error;
    refresh();
  }));
}

void SettingsPage::startImport(services::ImportFolder kind)
{
  if (importState_ == "importing")
    return;
  importState_ = "importing";
  importText_ = "Choose a folder to continue";
  importRunning_ = importErrorsOpen_ = false;
  importPercent_ = 0;
  importName_.clear();
  importResult_.clear();
  importError_.clear();
  importErrors_.clear();
  refresh();
  services().library().importFolder(kind, safe([this](services::Result<contract::LibraryImportResult> result) {
    importState_ = result && !result->cancelled ? "complete" : "idle";
    if (!result) {
      importError_ = result.error();
    } else if (!result->cancelled || result->imported > 0) {
      const auto& done = result.value();
      importResult_ = several(done.imported, "clip", "clips") + " imported";
      if (done.skipped > 0)
        importResult_ += ", " + std::to_string(done.skipped) + " skipped";
      if (!done.errors.empty())
        importResult_ += ", " + std::to_string(done.errors.size()) + " failed";
      importErrors_.assign(done.errors.begin(), done.errors.end());
    }
    refresh();
  }));
}

// --- app ---------------------------------------------------------------------

void SettingsPage::askPriority(bool on)
{
  const std::string restart = "Capture restarts, which clears the replay buffer.";
  confirm({.title = on ? "Turn on Recording priority?" : "Turn off Recording priority?",
           .text = on ? "Windows asks for administrator permission. " + restart : restart,
           .confirm = on ? "Turn on" : "Turn off",
           .owner = root()},
          [this, on](Answer answer) {
            if (answer != Answer::Confirm)
              return;
            services().capture().setRecordingPriority(on, safe([this](services::Result<contract::RecordingPriorityStatus> result) {
              if (!result)
                toast(result.error(), ToastKind::Error);
              refresh();
            }));
          });
}

void SettingsPage::askAcceleration(bool on)
{
  confirm({.title = "Save and restart?",
           .text = "Your settings are saved, then Shard restarts to change hardware acceleration.",
           .confirm = "Save and restart",
           .owner = root()},
          [this, on](Answer answer) {
            if (answer != Answer::Confirm)
              return;
            edit([on](contract::Settings& s) { s.app.hardwareAcceleration = on; });
            save([] {
              services().system().restartApp([](services::Status status) {
                if (!status)
                  toast(status.error(), ToastKind::Error);
              });
            });
          });
}

void SettingsPage::exportDiagnostics()
{
  if (std::exchange(diagnosticsBusy_, true))
    return;
  diagnosticsSaved_.clear();
  diagnosticsError_.clear();
  refresh();
  services().diagnostics().exportBundle(safe([this](services::Result<std::string> result) {
    diagnosticsBusy_ = false;
    if (result)
      diagnosticsSaved_ = result.value();
    else
      diagnosticsError_ = result.error();
    refresh();
  }));
}

} // namespace shard::ui::app::settings
