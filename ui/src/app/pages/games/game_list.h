// What the Games page lists, and the rules for the programs of a game. Nothing
// here knows about the page.
#pragma once

#include "services/app_services.h"

#include <RmlUi/Core/Types.h>

#include <optional>
#include <string>
#include <vector>

namespace shard::ui::app {

struct GameRow {
  Rml::String id, name, programs, origin, status, icon;
  bool running = false, own = false;
};

enum class GameFilter { All, Detected, Own };
const char* filterId(GameFilter filter);
GameFilter filterFromId(const std::string& id);

// "Steam", "Epic Games"; empty for one that is not known.
std::string launcherName(const std::string& type);

bool contains(const std::vector<std::string>& list, const std::string& text);

// Games with a program that is not excluded.
std::vector<contract::GameInfo> listedGames(const std::vector<contract::GameInfo>& games, const std::vector<std::string>& ignored);
// Sessions of programs that are not excluded, the captured one first.
std::vector<contract::GameSessionInfo> runningGames(const std::vector<contract::GameSessionInfo>& sessions, const std::vector<std::string>& ignored);
// Running ones first, then by name. Without icons.
std::vector<GameRow> gameRows(const std::vector<contract::GameInfo>& listed, const std::vector<contract::GameSessionInfo>& running,
                              GameFilter filter, const std::string& search);

std::string joinPrograms(const std::vector<std::string>& programs);
// "Game.exe, other.exe" as lower case names, each once.
std::vector<std::string> splitPrograms(const std::string& text);
// Why these cannot be the programs of a game, or empty.
std::string programsProblem(const std::vector<std::string>& programs, bool windows);
// The other game of the user that one of the programs belongs to.
std::string programsTakenBy(const std::vector<std::string>& programs, const std::vector<contract::GameInfo>& games, const std::string& exceptId);

// A name for a game that is added from this program.
std::string suggestedName(const services::ProcessInfo& process);

} // namespace shard::ui::app
