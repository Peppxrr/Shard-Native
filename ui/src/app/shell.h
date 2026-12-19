// The frame around every page: sidebar, capture controls, storage, window
// buttons. docs/UI-DESIGN.md "Shell".
#pragma once

#include "runtime/listeners.h"
#include "services/app_services.h"

#include <RmlUi/Core/DataModelHandle.h>

#include <memory>
#include <string>
#include <vector>

namespace shard::ui {
class Runtime;
}

namespace shard::ui::app {

class Shell {
public:
  explicit Shell(Runtime& runtime);
  ~Shell();

  void load();

private:
  void bind();
  void refresh();
  void nameToggle();
  bool layout(); // before every frame
  void clockTick();
  void showExport();

  Runtime& runtime_;
  Rml::DataModelHandle model_;
  std::vector<services::Subscription> subscriptions_;
  std::shared_ptr<void> frame_;
  runtime::TimerId clock_ = 0;
  bool collapsed_ = false;
  double clipSeconds_ = 60;

  // What the sidebar shows.
  struct {
    std::string name, state, icon, kind, tooltip, saveTitle, saveLabel, sidebarLabel, recordTime, storage, updateLabel, exportText, exportTitle;
    bool failed = false, saving = false, canSave = false, recording = false, canRecord = false, storageLimited = false, console = false, update = false, updateReady = false, exporting = false;
    float storagePercent = 0, exportPercent = 0;
  } shown_;
};

} // namespace shard::ui::app
