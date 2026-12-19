// `shard --uninstall`, which Windows starts for "Uninstall": asks what happens
// to the user's files, deletes what they chose and starts the uninstaller.
#pragma once

#include "runtime/tasks.h"
#include "services/own_files.h"

#include <RmlUi/Core/DataModelHandle.h>

#include <functional>
#include <string>
#include <vector>

namespace shard::ui {
class Runtime;
}

namespace shard::ui::app {

// What the screen has done, so that tests can do something else. All but
// `close` run on a thread of their own.
struct UninstallWork {
  std::function<services::OwnFiles()> look;
  std::function<std::string()> obstacle; // why it cannot start now; empty: it can
  std::function<bool()> removePriority;  // Recording priority; asks an administrator
  std::function<std::vector<std::string>(services::Keep)> remove; // returns what is left
  std::function<bool()> uninstall; // it ends this program
  std::function<void()> close;
};

class UninstallScreen {
public:
  UninstallScreen(Runtime& runtime, UninstallWork work);
  ~UninstallScreen();

  bool working() const { return working_; }

private:
  enum class Step { Obstacle, Priority, Files, Program, Done };
  struct Outcome {
    Step step = Step::Done; // where it stopped
    std::vector<std::string> left;
    std::string text;
  };
  void describe(const services::OwnFiles& files);
  void start();
  void finished(const Outcome& outcome);

  Runtime& runtime_;
  UninstallWork work_;
  Rml::DataModelHandle model_;
  // Of the document.
  std::string keep_ = "everything", places_, clips_ = "your clips", elsewhere_, problem_, problemText_;
  std::vector<std::string> left_;
  bool working_ = false;
  bool canSkip_ = false; // the problem is one to live with
  Step stopped_ = Step::Done;
  bool skipPriority_ = false, skipFiles_ = false;
  runtime::Job looking_, job_;
};

} // namespace shard::ui::app
