#include "app/pages/games/game_list.h"

#include "services/text.h"

#include <algorithm>
#include <cctype>
#include <utility>

namespace shard::ui::app {

namespace {

using services::lowerText;
using services::trimText;

struct Launcher {
  const char* type;
  const char* name;
};
constexpr Launcher kLaunchers[] = {{"steam", "Steam"},         {"epic", "Epic Games"},      {"gog", "GOG Galaxy"},  {"ubisoft", "Ubisoft Connect"},
                                   {"ea", "EA app"},           {"battlenet", "Battle.net"}, {"riot", "Riot Client"}, {"msstore", "Microsoft Store"}};

bool excluded(const std::vector<std::string>& ignored, const std::string& exe)
{
  const std::string key = lowerText(exe);
  return std::any_of(ignored.begin(), ignored.end(), [&](const std::string& other) { return lowerText(other) == key; });
}

// Letters and digits only, to compare "Hollow Meridian" with hollowmeridian.
std::string bare(const std::string& text)
{
  std::string result;
  for (const unsigned char c : text)
    if (std::isalnum(c) || c >= 0x80)
      result += static_cast<char>(std::tolower(c));
  return result;
}

std::string withoutExe(const std::string& program)
{
  const std::string key = lowerText(program);
  return key.size() > 4 && key.ends_with(".exe") ? program.substr(0, program.size() - 4) : program;
}

} // namespace

const char* filterId(GameFilter filter) { return filter == GameFilter::Own ? "user" : filter == GameFilter::Detected ? "discovered" : "all"; }

GameFilter filterFromId(const std::string& id)
{
  return id == "user" ? GameFilter::Own : id == "discovered" ? GameFilter::Detected : GameFilter::All;
}

std::string launcherName(const std::string& type)
{
  for (const Launcher& launcher : kLaunchers)
    if (type == launcher.type)
      return launcher.name;
  return {};
}

bool contains(const std::vector<std::string>& list, const std::string& text) { return std::find(list.begin(), list.end(), text) != list.end(); }

std::vector<contract::GameInfo> listedGames(const std::vector<contract::GameInfo>& games, const std::vector<std::string>& ignored)
{
  std::vector<contract::GameInfo> result;
  for (const contract::GameInfo& game : games)
    if (game.executables.empty() ||
        !std::all_of(game.executables.begin(), game.executables.end(), [&](const std::string& exe) { return excluded(ignored, exe); }))
      result.push_back(game);
  return result;
}

std::vector<contract::GameSessionInfo> runningGames(const std::vector<contract::GameSessionInfo>& sessions, const std::vector<std::string>& ignored)
{
  std::vector<contract::GameSessionInfo> result;
  for (const contract::GameSessionInfo& session : sessions)
    if (!excluded(ignored, session.exe))
      result.push_back(session);
  std::stable_partition(result.begin(), result.end(), [](const auto& session) { return session.primary; });
  return result;
}

std::vector<GameRow> gameRows(const std::vector<contract::GameInfo>& listed, const std::vector<contract::GameSessionInfo>& running,
                              GameFilter filter, const std::string& search)
{
  const std::string wanted = lowerText(trimText(search));
  std::vector<std::pair<std::string, GameRow>> rows; // with the name to sort by
  for (const contract::GameInfo& game : listed) {
    GameRow row;
    row.own = game.source == "user";
    if ((filter == GameFilter::Own && !row.own) || (filter == GameFilter::Detected && row.own))
      continue;
    const std::string key = lowerText(game.name), programs = joinPrograms(game.executables);
    if (!wanted.empty() && key.find(wanted) == std::string::npos && lowerText(programs).find(wanted) == std::string::npos)
      continue;
    row.id = game.id;
    row.name = game.name;
    row.programs = programs.empty() ? "No program" : programs;
    const std::string launcher = game.launchers.empty() ? std::string() : launcherName(game.launchers.front().type);
    row.origin = row.own ? "Added by you" : launcher.empty() ? "Detected" : launcher;
    row.running = std::any_of(running.begin(), running.end(), [&](const contract::GameSessionInfo& session) {
      return session.gameId == game.id ||
             std::any_of(game.executables.begin(), game.executables.end(), [&](const std::string& exe) { return lowerText(exe) == lowerText(session.exe); });
    });
    row.status = row.running ? "Running" : game.stale ? "Not installed" : "Not running";
    rows.emplace_back(key, std::move(row));
  }
  std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
    return a.second.running != b.second.running ? a.second.running : a.first < b.first;
  });
  std::vector<GameRow> result;
  result.reserve(rows.size());
  for (auto& [key, row] : rows)
    result.push_back(std::move(row));
  return result;
}

std::string joinPrograms(const std::vector<std::string>& programs)
{
  std::string text;
  for (const std::string& program : programs)
    text += (text.empty() ? "" : ", ") + program;
  return text;
}

std::vector<std::string> splitPrograms(const std::string& text)
{
  std::vector<std::string> result;
  for (size_t start = 0; start <= text.size();) {
    const size_t end = std::min(text.find(',', start), text.size());
    const std::string program = lowerText(trimText(text.substr(start, end - start)));
    if (!program.empty() && !contains(result, program))
      result.push_back(program);
    start = end + 1;
  }
  return result;
}

std::string programsProblem(const std::vector<std::string>& programs, bool windows)
{
  for (const std::string& program : programs) {
    if (program.find_first_of("\\/:") != std::string::npos)
      return std::string("Enter the file name only, such as ") + (windows ? "game.exe" : "game or game.exe") + ", without its folder.";
    // Linux has native names next to the .exe names of Proton games.
    if (windows && !program.ends_with(".exe"))
      return program + " is not a program. The name ends in .exe, such as game.exe.";
  }
  return {};
}

std::string programsTakenBy(const std::vector<std::string>& programs, const std::vector<contract::GameInfo>& games, const std::string& exceptId)
{
  for (const contract::GameInfo& game : games)
    if (game.source == "user" && game.id != exceptId)
      for (const std::string& exe : game.executables)
        if (contains(programs, lowerText(exe)))
          return game.name;
  return {};
}

std::string suggestedName(const services::ProcessInfo& process)
{
  const std::string name = withoutExe(process.exe);
  // Most windows of a game are titled like it, but others show a document or
  // a web page first.
  return !bare(process.title).empty() && bare(process.title) == bare(name) ? trimText(process.title) : name;
}

} // namespace shard::ui::app
