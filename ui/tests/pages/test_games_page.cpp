// The Games page by mouse and keyboard, in the real shell with the sample
// games, and the rules for names and programs. An argument names a folder for
// pictures of each state.
#include "page_test.h"

#include "app/pages/games/game_list.h"

#include <algorithm>

using namespace pagetest;
using namespace shard::ui::app;

namespace {

std::vector<std::string> names(Runtime& ui)
{
  Rml::ElementList found;
  ui.document()->QuerySelectorAll(found, "#rows .games__name");
  std::vector<std::string> result;
  for (Rml::Element* e : found)
    if (e->IsVisible(true))
      result.push_back(dom::trimmed(dom::textOf(e)));
  return result;
}
bool lists(Runtime& ui, const std::string& name) { return contains(names(ui), name); }

Rml::Element* row(Runtime& ui, const std::string& name)
{
  Rml::ElementList found;
  ui.document()->QuerySelectorAll(found, "#rows .games__row");
  for (Rml::Element* e : found)
    if (dom::trimmed(dom::textOf(e->QuerySelector(".games__name"))) == name)
      return e;
  return nullptr;
}
std::string cell(Runtime& ui, const std::string& name, const std::string& selector)
{
  Rml::Element* e = row(ui, name);
  e = e ? e->QuerySelector(selector) : nullptr;
  return e ? dom::trimmed(dom::textOf(e)) : "<missing>";
}
void act(Runtime& ui, const std::string& name, const std::string& action)
{
  Rml::Element* e = row(ui, name);
  e = e ? e->QuerySelector("[data-action=\"" + action + "\"]") : nullptr;
  CHECK(e != nullptr && e->IsVisible(true));
  if (e)
    uitest::clickAt(ui, uitest::centre(e));
  settle(ui);
}
void menu(Runtime& ui, const std::string& name)
{
  if (Rml::Element* e = row(ui, name))
    uitest::clickAt(ui, uitest::centre(e), 1);
  settle(ui);
}

std::vector<std::string> ignored(Runtime& ui)
{
  std::vector<std::string> result;
  bool answered = false;
  app::services().games().listIgnored([&](const auto& answer) {
    answered = true;
    if (answer)
      result = answer.value();
  });
  CHECK(uitest::waitFor(ui, [&] { return answered; }));
  return result;
}

std::string value(Runtime& ui, const std::string& selector) { return uitest::attribute(ui, selector, "value"); }
// The row of a game may have belonged to another one before, and its buttons
// have to say whose they are now.
void checkTooltips(Runtime& ui)
{
  size_t own = 0;
  for (const std::string& name : names(ui)) {
    Rml::Element* edit = row(ui, name)->QuerySelector("[data-action=\"edit\"]");
    if (!edit || !edit->IsVisible(true))
      continue;
    ++own;
    CHECK_EQ(edit->GetAttribute<Rml::String>("title", ""), "Edit " + name);
  }
  CHECK(own > 0);
}

bool dialogOpen(Runtime& ui) { return uitest::count(ui, ".modal") == 1; }
void pick(Runtime& ui, const std::string& exe)
{
  const std::string selector = ".program[data-exe=\"" + exe + "\"]";
  if (Rml::Element* e = uitest::find(ui, selector))
    e->ScrollIntoView(false);
  settle(ui);
  click(ui, selector);
}
void fill(Runtime& ui, const std::string& selector, const std::string& text)
{
  click(ui, selector);
  retype(ui, text);
}

void testRules()
{
  CHECK(splitPrograms(" Game.exe, other.EXE,, game.exe ") == (std::vector<std::string>{"game.exe", "other.exe"}));
  CHECK(splitPrograms(" , ").empty());
  CHECK(programsProblem({"game.exe"}, true).empty());
  CHECK(!programsProblem({"game.exe", "c:\\games\\other.exe"}, true).empty());
  CHECK(!programsProblem({"game"}, true).empty());
  CHECK(programsProblem({"game"}, false).empty());
  CHECK(!programsProblem({"bin/game"}, false).empty());
  CHECK_EQ(suggestedName({"hollowmeridian.exe", 1, "Hollow Meridian"}), std::string("Hollow Meridian"));
  CHECK_EQ(suggestedName({"notepad.exe", 1, "notes.txt"}), std::string("notepad"));
  CHECK_EQ(suggestedName({"game", 1, ""}), std::string("game"));

  shard::contract::GameInfo own, found, both;
  own.id = "u:b", own.name = "beta", own.source = "user", own.executables = {"beta.exe"};
  found.id = "d:a", found.name = "Alpha", found.executables = {"alpha.exe"}, found.launchers = {{"battlenet", "x"}};
  both.id = "d:c", both.name = "Gamma", both.executables = {"gamma.exe", "launcher.exe"}, both.launchers = {{"other", "y"}};
  const std::vector<shard::contract::GameInfo> games = {own, found, both};
  CHECK_EQ(programsTakenBy({"beta.exe"}, games, ""), std::string("beta"));
  CHECK(programsTakenBy({"beta.exe"}, games, "u:b").empty());
  CHECK(programsTakenBy({"alpha.exe"}, games, "").empty()); // a detected game may become one's own
  // A game leaves the list when all of its programs are excluded.
  CHECK_EQ(listedGames(games, {"GAMMA.exe"}).size(), size_t(3));
  CHECK_EQ(listedGames(games, {"gamma.exe", "launcher.exe"}).size(), size_t(2));

  shard::contract::GameSessionInfo first, second;
  first.gameId = "d:c", first.exe = "gamma.exe";
  second.gameId = "elsewhere", second.exe = "Beta.exe", second.primary = true;
  const auto running = runningGames({first, second}, {});
  CHECK(running.size() == 2 && running[0].primary);
  CHECK_EQ(runningGames({first, second}, {"beta.exe"}).size(), size_t(1));
  const auto rows = gameRows(games, running, GameFilter::All, "");
  CHECK(rows.size() == 3 && rows[0].name == "beta" && rows[1].name == "Gamma" && rows[2].name == "Alpha");
  CHECK(rows[0].running && rows[0].own && rows[1].running && !rows[2].running);
  CHECK(rows[0].origin == "Added by you" && rows[1].origin == "Detected" && rows[2].origin == "Battle.net");
  CHECK_EQ(gameRows(games, running, GameFilter::Own, "").size(), size_t(1));
  CHECK_EQ(gameRows(games, running, GameFilter::Detected, " LAUNCH ").size(), size_t(1));
}

void testList()
{
  App app("replay", 1600, 1000, "games");
  Runtime& ui = app.ui();
  picture(ui, "games");
  CHECK_EQ(names(ui).size(), size_t(9));
  CHECK(names(ui)[0] == "Hollow Meridian" && names(ui)[1] == "Bastion Nine");
  CHECK_EQ(cell(ui, "Hollow Meridian", ".games__status"), std::string("Running"));
  CHECK_EQ(cell(ui, "Koi", ".games__status"), std::string("Not running"));
  CHECK_EQ(cell(ui, "Koi", ".games-cell--origin"), std::string("Epic Games"));
  checkTooltips(ui);
  CHECK(row(ui, "Hollow Meridian")->GetAttribute<Rml::String>("data-running", "") == "true");
  CHECK(shown(ui, "[data-shard-slot=\"games-status\"]").find("Hollow Meridian") != std::string::npos);
  CHECK_EQ(uitest::attribute(ui, "#games", "data-options"), std::string("beside"));

  // Search and filter, by keyboard.
  press(ui, KI_F, KM_CTRL);
  retype(ui, "win64");
  CHECK(names(ui) == std::vector<std::string>{"Ironwake Online"});
  retype(ui, "nothing like this");
  CHECK(names(ui).empty() && visible(ui, "#clear-filters"));
  picture(ui, "games-no-match");
  click(ui, "#clear-filters");
  CHECK_EQ(names(ui).size(), size_t(9));
  click(ui, "#filter");
  CHECK(choose(ui, "Added by you"));
  CHECK(names(ui) == std::vector<std::string>{"Pixel Golf 2"});
  checkTooltips(ui);
  click(ui, "#filter");
  CHECK(choose(ui, "All games"));

  // Excluding a game, and the way to the list it went to.
  act(ui, "Koi", "exclude");
  CHECK(!lists(ui, "Koi") && contains(ignored(ui), "koi.exe"));
  picture(ui, "games-excluded-toast");
  click(ui, ".toast__action");
  CHECK(lists(ui, "koi.exe") && lists(ui, "benchmark.exe") && !visible(ui, "#filter"));
  picture(ui, "excluded");
  press(ui, KI_F, KM_CTRL);
  retype(ui, "bench");
  CHECK(names(ui) == std::vector<std::string>{"benchmark.exe"});
  act(ui, "benchmark.exe", "restore");
  CHECK(!contains(ignored(ui), "benchmark.exe") && names(ui).empty());
  click(ui, "#clear-filters");
  menu(ui, "koi.exe");
  CHECK(choose(ui, "Restore"));
  CHECK(!contains(ignored(ui), "koi.exe"));

  click(ui, "#exclude");
  CHECK(dialogOpen(ui) && !visible(ui, "#game-name") && disabled(ui, "#game-save"));
  pick(ui, "musicplayer.exe");
  pick(ui, "chat.exe");
  picture(ui, "exclude");
  press(ui, KI_RETURN);
  CHECK(!dialogOpen(ui) && contains(ignored(ui), "chat.exe") && contains(ignored(ui), "musicplayer.exe"));
  CHECK(lists(ui, "chat.exe"));

  // The tabs by keyboard.
  uitest::find(ui, "#tabs")->Focus(true);
  press(ui, KI_LEFT);
  CHECK(lists(ui, "Hollow Meridian"));

  // These two save at once.
  const auto& settings = app::services().settings().get();
  CHECK(!settings.game.autoRecord && !settings.game.verboseDetection);
  click(ui, "#auto-record");
  CHECK(app::services().settings().get().game.autoRecord);
  uitest::find(ui, "#verbose")->Focus(true);
  press(ui, KI_SPACE);
  CHECK(app::services().settings().get().game.verboseDetection && app::services().settings().get().game.autoRecord);
  click(ui, "#auto-record");
  CHECK(!app::services().settings().get().game.autoRecord);
}

void testDialogs()
{
  App app("idle", 1600, 1000, "games");
  Runtime& ui = app.ui();
  CHECK(shown(ui, "[data-shard-slot=\"games-status\"]").find("Waiting for a game") != std::string::npos);

  // Picking a program fills in both fields.
  click(ui, "#add");
  CHECK(dialogOpen(ui) && disabled(ui, "#game-save"));
  CHECK_EQ(uitest::count(ui, ".program"), 6);
  picture(ui, "add-empty");
  uitest::type(ui, "late night");
  settle(ui);
  CHECK_EQ(uitest::count(ui, ".program"), 1);
  pick(ui, "musicplayer.exe");
  CHECK(value(ui, "#game-programs") == "musicplayer.exe" && value(ui, "#game-name") == "musicplayer");
  pick(ui, "musicplayer.exe");
  CHECK(value(ui, "#game-programs").empty() && value(ui, "#game-name").empty() && disabled(ui, "#game-save"));
  click(ui, "#program-search");
  retype(ui, "");
  pick(ui, "hollowmeridian.exe");
  CHECK_EQ(value(ui, "#game-name"), std::string("Hollow Meridian"));
  pick(ui, "stream-tool.exe");
  CHECK_EQ(value(ui, "#game-programs"), std::string("hollowmeridian.exe, stream-tool.exe"));
  fill(ui, "#game-name", "My game");
  pick(ui, "stream-tool.exe");
  CHECK_EQ(value(ui, "#game-name"), std::string("My game"));
  picture(ui, "add");

  // What cannot be a program of it.
  fill(ui, "#game-programs", "C:\\Games\\my.exe");
  press(ui, KI_RETURN);
  CHECK(dialogOpen(ui) && shown(ui, "#game-error").find("without its folder") != std::string::npos);
  picture(ui, "add-error");
  fill(ui, "#game-programs", "pixelgolf2.exe");
  CHECK(!visible(ui, "#game-error"));
  press(ui, KI_RETURN);
  CHECK(shown(ui, "#game-error").find("Pixel Golf 2 already uses") == 0);
  fill(ui, "#game-programs", "Benchmark.exe");
  press(ui, KI_RETURN);
  CHECK(!dialogOpen(ui));
  CHECK_EQ(cell(ui, "My game", ".games-cell--programs"), std::string("benchmark.exe"));
  CHECK_EQ(cell(ui, "My game", ".games-cell--origin"), std::string("Added by you"));

  // Esc leaves everything as it was.
  click(ui, "#add");
  press(ui, KI_ESCAPE);
  CHECK(!dialogOpen(ui));

  // Detected games have no way to change them, only one to exclude them.
  menu(ui, "Koi");
  CHECK(menuItem(ui, "Exclude") && !menuItem(ui, "Edit"));
  press(ui, KI_ESCAPE);
  menu(ui, "My game");
  CHECK(menuItem(ui, "Remove from the list") && menuItem(ui, "Exclude"));
  CHECK(choose(ui, "Edit"));
  CHECK(dialogOpen(ui) && value(ui, "#game-name") == "My game" && value(ui, "#game-programs") == "benchmark.exe");
  CHECK_EQ(uitest::focused(ui), std::string("input#game-name"));
  picture(ui, "edit");
  retype(ui, "Renamed game");
  fill(ui, "#game-programs", "benchmark.exe, second.exe");
  click(ui, "#game-save");
  CHECK(!dialogOpen(ui) && !lists(ui, "My game"));
  CHECK_EQ(cell(ui, "Renamed game", ".games-cell--programs"), std::string("benchmark.exe, second.exe"));

  // Removed is not excluded.
  act(ui, "Renamed game", "edit");
  click(ui, "#game-remove");
  CHECK(!dialogOpen(ui) && !lists(ui, "Renamed game"));
  CHECK(!contains(ignored(ui), "second.exe"));
  menu(ui, "Pixel Golf 2");
  CHECK(choose(ui, "Remove from the list"));
  CHECK(!lists(ui, "Pixel Golf 2") && !contains(ignored(ui), "pixelgolf2.exe"));

  // Excluding one after the other by keyboard: the focus stays in the list.
  row(ui, "Hollow Meridian")->QuerySelector("[data-action=\"exclude\"]")->Focus(true);
  press(ui, KI_RETURN);
  CHECK(!lists(ui, "Hollow Meridian"));
  CHECK(ui.context().GetFocusElement() == row(ui, "Ironwake Online")->QuerySelector("[data-action=\"exclude\"]"));
  press(ui, KI_RETURN);
  CHECK(!lists(ui, "Ironwake Online") && lists(ui, "Koi"));

  // A change made elsewhere arrives by itself.
  app::services().games().add({"From elsewhere", {"elsewhere.exe"}, {}, false});
  settle(ui);
  CHECK(lists(ui, "From elsewhere"));
}

void testNarrow()
{
  for (const auto& [width, under] : {std::pair{800, false}, std::pair{560, true}}) {
    App app("replay", width, 900, "games");
    Runtime& ui = app.ui();
    CHECK_EQ(uitest::attribute(ui, "#games", "data-options"), std::string("below"));
    CHECK_EQ(visible(ui, ".games__under"), under);
    CHECK_EQ(visible(ui, "#rows .games-cell--programs"), !under);
    // The columns stand under their titles.
    const float title = dom::rectOf(uitest::find(ui, ".games-columns .games-cell--status")).x;
    CHECK(std::abs(dom::rectOf(row(ui, "Koi")->QuerySelector(".games__status")).x - title) < 1);
    // Everything on the right can be reached.
    Rml::Element* exclude = row(ui, "Pixel Golf 2")->QuerySelector("[data-action=\"exclude\"]");
    CHECK(dom::rectOf(exclude).x + dom::rectOf(exclude).width <= static_cast<float>(width));
    click(ui, "#verbose");
    CHECK(app::services().settings().get().game.verboseDetection);
    click(ui, "#add");
    CHECK(dom::rectOf(uitest::find(ui, ".modal__panel")).width <= static_cast<float>(width));
    picture(ui, "add-" + std::to_string(width));
  }
  App app("replay", 2560, 1080, "games");
  Runtime& ui = app.ui();
  const auto first = dom::rectOf(row(ui, "Hollow Meridian")), second = dom::rectOf(row(ui, "Bastion Nine"));
  CHECK(first.y == second.y && second.x > first.x + first.width);
  const float title = dom::rectOf(uitest::find(ui, ".games-columns__second .games-cell--status")).x;
  CHECK(std::abs(dom::rectOf(row(ui, "Bastion Nine")->QuerySelector(".games__status")).x - title) < 1);
}

void testStates()
{
  {
    App app("empty", 1100, 760, "games");
    CHECK(shown(app.ui(), ".games-empty").find("No games yet.") == 0);
    click(app.ui(), "#tabs [value=\"excluded\"]");
    CHECK(shown(app.ui(), ".games-empty").find("No apps are excluded.") == 0);
    click(app.ui(), "#tabs [value=\"games\"]");
  }
  {
    App app("starting", 1100, 760, "games");
    CHECK(shown(app.ui(), ".games-empty").find("Loading games") == 0);
    CHECK(!visible(app.ui(), "#try-again"));
    picture(app.ui(), "games-loading");
  }
  App app("core-failed", 1100, 760, "games");
  Runtime& ui = app.ui();
  CHECK(shown(ui, ".games-empty").find("not running") != std::string::npos);
  CHECK(visible(ui, "#try-again"));
  picture(ui, "games-failed");
  // A failed change says so where it was made, and nothing typed is lost.
  click(ui, "#add");
  pick(ui, "notepad.exe");
  press(ui, KI_RETURN);
  CHECK(dialogOpen(ui) && visible(ui, "#game-error") && !disabled(ui, "#game-save"));
  CHECK_EQ(value(ui, "#game-programs"), std::string("notepad.exe"));
  press(ui, KI_ESCAPE);
  CHECK(!dialogOpen(ui));
}

void run()
{
  testRules();
  testList();
  testDialogs();
  testNarrow();
  testStates();
}

} // namespace

int main(int argc, char** argv) { return finish(argc, argv, run); }
