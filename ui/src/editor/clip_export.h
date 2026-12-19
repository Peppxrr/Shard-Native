// One export at a time, as the editor and the library run it: the progress, the
// question before something stops it, the new clip in the library and the
// dialog at the end.
#pragma once

#include "editor/editor_media.h"
#include "runtime/view.h"
#include "services/async.h"
#include "widgets/overlays.h"

#include "shard/contract/rpc.h"

#include <functional>
#include <memory>
#include <string>

namespace shard::ui {
class Runtime;
}

namespace shard::ui::editor {

class ClipExport {
public:
  // `owner` is the page while it is on screen and null while it is hidden:
  // then a notice takes the place of the dialog. `changed` runs when the
  // export starts, moves on or ends.
  ClipExport(Runtime& runtime, std::function<Rml::Element*()> owner, std::function<void()> changed);
  ~ClipExport();

  // With the export settings, into the clips folder.
  void start(const contract::ClipRecord& clip, const media::TimelinePlan& plan);
  void cancel();

  bool running() const { return running_; }
  const std::string& clip() const { return clip_.id; }
  const contract::ClipRecord& record() const { return clip_; }
  const std::string& text() const { return text_; } // "Encoding 42%, 12s left"
  float percent() const { return percent_; }

  // For View::mayLeave(): true when nothing is running. Otherwise asks, and
  // stops the export and runs `leave` when the user agrees.
  bool mayLeave(View::Leaving why, std::function<void()> leave);

private:
  friend void keepExporting(std::unique_ptr<ClipExport> running);
  void report();
  void progress(const ExportProgress& progress);
  void done(const ExportResult& result);

  Runtime& runtime_;
  std::function<Rml::Element*()> owner_;
  std::function<void()> changed_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::shared_ptr<void> pump_;
  contract::ClipRecord clip_;
  double firstPicture_ = 0;
  std::unique_ptr<EditorMedia> media_;
  services::CancelToken still_;
  LayerId question_ = 0;
  std::string text_;
  float percent_ = 0;
  bool running_ = false;
};

// The export that runs, wherever it was started, for the sidebar. Null: none.
// There is never a second one.
ClipExport* runningExport();
// It started, moved on or ended.
services::Signal<>& runningExportChanged();

// For a page that closes while its export runs: the export goes on by itself
// and says in a notice how it ended. Does nothing with one that has ended.
void keepExporting(std::unique_ptr<ClipExport> running);
// Before the program ends: asks like ClipExport::mayLeave() when an export goes
// on without a page. Pages ask for their own.
bool keptExportMayQuit(std::function<void()> quit);
void stopKeptExport();

} // namespace shard::ui::editor
