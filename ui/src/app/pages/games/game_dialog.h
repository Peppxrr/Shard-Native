// The dialogs that add a game, change one of the user's games and exclude a
// program. All three start with the programs that run right now.
#pragma once

#include "services/app_services.h"
#include "widgets/overlays.h"

#include <functional>
#include <string>
#include <vector>

namespace shard::ui::app {

struct GameDialogOptions {
  enum class Kind { Add, Edit, Exclude };
  Kind kind = Kind::Add;
  Rml::Element* owner = nullptr;
  contract::GameInfo game;               // the one to edit
  std::vector<contract::GameInfo> games; // all, to find programs used twice
  std::vector<std::string> ignored;
  // Each answers once; the dialog stays open with the reason when it fails.
  // The name is empty when a program is excluded.
  std::function<void(const services::UserGame& game, services::StatusCallback done)> save;
  std::function<void(services::StatusCallback done)> remove;
};

LayerId openGameDialog(GameDialogOptions options);

} // namespace shard::ui::app
