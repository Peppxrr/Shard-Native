// The first start after the old Electron app: shows how its removal goes and
// asks what to do when it does not work out. docs/MOVING.md has the rules.
#pragma once

#include "update/electron_migration.h"

#include <RmlUi/Core/DataModelHandle.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::ui {
class Runtime;
}

namespace shard::ui::app {

// Goes through the move with the user, if there is one, before anything else of
// Shard starts. False: the user closed the window, so Shard ends. `showAgain` is
// set meanwhile, for a second start of Shard.
bool moveFromOldApp(Runtime& runtime, const std::string& userData, std::function<void()>& showAgain);

// The same with somebody else doing the work, for tests.
struct MoveWork {
  std::function<update::MigrationResult()> run; // on a thread of its own
  std::function<void(std::function<void(update::MigrationStep)>)> onStep;
  std::function<void()> keep;
};
bool goThroughMove(Runtime& runtime, const MoveWork& work, std::function<void()>& showAgain);

// The screen by itself.
class MoveScreen {
public:
  enum class Choice { Again, Continue, Keep };

  MoveScreen(Runtime& runtime, std::function<void(Choice)> choose);
  ~MoveScreen();

  void working(update::MigrationStep step);
  void finished(const update::MigrationResult& result);

private:
  struct Button {
    std::string label;
    Choice choice = Choice::Continue;
  };
  struct Step {
    std::string name, state; // done | running | stuck | waiting
  };
  void show(std::string title, std::string text, std::string hint, Button primary, Button secondary);
  void markSteps(const char* current);

  Runtime& runtime_;
  std::function<void(Choice)> choose_;
  Rml::DataModelHandle model_;
  Button primary_, secondary_;
  std::string title_, text_, hint_;
  std::vector<Step> steps_;
  size_t step_ = 0;
};

} // namespace shard::ui::app
