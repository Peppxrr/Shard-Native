// The Games page: which games Shard knows, which programs it leaves alone, and
// how it records and detects. docs/UI-DESIGN.md "Games".
#include "app/app.h"
#include "app/pages/games/game_dialog.h"
#include "app/pages/games/game_list.h"
#include "app/pages/pages.h"
#include "runtime/runtime.h"
#include "services/text.h"
#include "widgets/control.h"
#include "widgets/dom.h"
#include "widgets/field.h"
#include "widgets/menu.h"
#include "widgets/toast.h"

#include <RmlUi/Core/DataModelHandle.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <utility>

namespace shard::ui::app {

namespace {

// The options stand beside the list from this width of the page on.
constexpr float kOptionsBeside = 1040;

struct ExcludedApp {
  Rml::String name, icon;
};

using Work = std::function<void(services::StatusCallback)>;

// One after the other; the first failure ends it.
void inOrder(std::vector<Work> work, services::StatusCallback done)
{
  if (work.empty()) {
    done(services::okStatus());
    return;
  }
  Work first = std::move(work.front());
  work.erase(work.begin());
  first([work = std::move(work), done = std::move(done)](const services::Status& status) {
    if (status)
      inOrder(work, done);
    else
      done(status);
  });
}

class GamesPage final : public View {
public:
  std::string source() const override { return "rml/games.rml"; }

  void bind() override
  {
    tab_ = recall<std::string>("games.tab", "games") == "excluded" ? "excluded" : "games";
    filter_ = filterId(filterFromId(recall<std::string>("games.filter", "all")));

    auto data = model("games");
    if (auto s = data.RegisterStruct<GameRow>()) {
      s.RegisterMember("id", &GameRow::id);
      s.RegisterMember("name", &GameRow::name);
      s.RegisterMember("programs", &GameRow::programs);
      s.RegisterMember("origin", &GameRow::origin);
      s.RegisterMember("status", &GameRow::status);
      s.RegisterMember("icon", &GameRow::icon);
      s.RegisterMember("running", &GameRow::running);
      s.RegisterMember("own", &GameRow::own);
    }
    if (auto s = data.RegisterStruct<Session>()) {
      s.RegisterMember("name", &Session::name);
      s.RegisterMember("program", &Session::program);
      s.RegisterMember("icon", &Session::icon);
      s.RegisterMember("primary", &Session::primary);
    }
    if (auto s = data.RegisterStruct<ExcludedApp>()) {
      s.RegisterMember("name", &ExcludedApp::name);
      s.RegisterMember("icon", &ExcludedApp::icon);
    }
    data.RegisterArray<std::vector<GameRow>>();
    data.RegisterArray<std::vector<Session>>();
    data.RegisterArray<std::vector<ExcludedApp>>();
    data.Bind("tab", &tab_);
    data.Bind("filter", &filter_);
    data.Bind("search", &search_);
    data.Bind("count_games", &countGames_);
    data.Bind("count_excluded", &countExcluded_);
    data.Bind("rows", &rows_);
    data.Bind("excluded", &excluded_);
    data.Bind("listed", &listed_);
    data.Bind("sessions", &sessions_);
    data.Bind("empty", &empty_);
    data.Bind("empty_text", &emptyText_);
    data.Bind("error", &error_);
    data.Bind("loaded", &loaded_);
    data.Bind("busy", &busy_);
    data.Bind("auto_record", &autoRecord_);
    data.Bind("verbose", &verbose_);

    auto action = [&](const char* name, std::function<void(const std::string&)> run) {
      data.BindEventCallback(name, [run = std::move(run)](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
        run(a.empty() ? std::string() : a[0].Get<Rml::String>());
      });
    };
    action("show_tab", [this](const std::string& tab) { showTab(tab); });
    action("set_filter", [this](const std::string& filter) {
      filter_ = filterId(filterFromId(filter));
      remember("games.filter", filter_);
      show();
    });
    action("clear_filters", [this](const std::string&) { clearFilters(); });
    action("refresh", [this](const std::string&) { refresh(); });
    action("add", [this](const std::string&) { openDialog(GameDialogOptions::Kind::Add); });
    action("exclude_app", [this](const std::string&) { openDialog(GameDialogOptions::Kind::Exclude); });
    action("edit", [this](const std::string& id) { edit(id); });
    action("exclude", [this](const std::string& id) { exclude(id); });
    action("restore", [this](const std::string& exe) { restore(exe); });
    handle_ = data.GetModelHandle();

    auto& all = services();
    keep(all.games().changed.subscribe([this] { refresh(); }));
    keep(all.core().statusChanged.subscribe([this](const auto&) { refresh(); }));
    keep(all.settings().changed.subscribe([this](const auto&) { showSettings(); }));
    keep(runtime().onLayout([this] { return arrange(); }));
    showSettings();
  }

  void mounted() override
  {
    page_ = find("#games");
    on("#search", "change", [this](Rml::Event& e) {
      search_ = e.GetParameter<Rml::String>("value", "");
      show();
    });
    on("#rows", "contextmenu", [this](Rml::Event& e) { rowMenu(e); });
    on("#auto-record", "change", [this](Rml::Event& e) {
      const bool on = isChecked(e.GetCurrentElement());
      change([on](contract::Settings& settings) { settings.game.autoRecord = on; });
    });
    on("#verbose", "change", [this](Rml::Event& e) {
      const bool on = isChecked(e.GetCurrentElement());
      change([on](contract::Settings& settings) { settings.game.verboseDetection = on; });
    });
    shortcut("Ctrl+F", [this] {
      if (auto* search = dynamic_cast<FieldElement*>(find("#search")))
        search->focusInput(true);
    });
    shortcut("F5", [this] { refresh(); });
    show();
    refresh();
  }

  void unmounted() override { *alive_ = false; }
  void resumed() override { refresh(); }

private:
  struct Session {
    Rml::String name, program, icon;
    bool primary = false;
  };

  // --- loading -------------------------------------------------------------------

  // Three answers make one picture of the lists. A newer request drops the
  // answers to an older one.
  void refresh()
  {
    struct Answers {
      std::vector<contract::GameInfo> games;
      std::vector<std::string> ignored;
      std::vector<contract::GameSessionInfo> sessions;
      std::string error;
      int missing = 3;
    };
    const int request = ++request_;
    const auto answers = std::make_shared<Answers>();
    const auto arrived = [this, request, answers, alive = alive_](const std::string& error) {
      if (!error.empty() && answers->error.empty())
        answers->error = error;
      if (--answers->missing > 0 || !*alive || request != request_)
        return;
      // While the core starts there is nothing to report yet; it says when it
      // is ready.
      const services::CorePhase phase = services().core().status().phase;
      const bool waiting = phase != services::CorePhase::Ready && phase != services::CorePhase::Failed;
      error_ = waiting ? "" : answers->error;
      if (!answers->error.empty()) {
        running_.clear();
      } else {
        loaded_ = true;
        games_ = std::move(answers->games);
        ignored_ = std::move(answers->ignored);
        running_ = runningGames(answers->sessions, ignored_);
        std::sort(ignored_.begin(), ignored_.end());
        loadIcons();
      }
      show();
    };
    auto& games = services().games();
    games.list([answers, arrived](const services::Result<std::vector<contract::GameInfo>>& result) {
      if (result)
        answers->games = result.value();
      arrived(result ? "" : result.error());
    });
    games.listIgnored([answers, arrived](const services::Result<std::vector<std::string>>& result) {
      if (result)
        answers->ignored = result.value();
      arrived(result ? "" : result.error());
    });
    games.sessions([answers, arrived](const services::Result<std::vector<contract::GameSessionInfo>>& result) {
      if (result)
        answers->sessions = result.value();
      arrived(result ? "" : result.error());
    });
  }

  void loadIcons()
  {
    std::vector<contract::GameIconRequest> games;
    std::vector<std::string> apps;
    for (const contract::GameInfo& game : games_)
      if (!icons_.contains(game.id))
        games.push_back({game.id, game.name, game.executables, game.installPaths, game.launchers, std::nullopt});
    // The path of the running program finds an icon where the list has none.
    for (const contract::GameSessionInfo& session : running_) {
      const auto request = std::find_if(games.begin(), games.end(), [&](const auto& game) { return game.id == session.gameId; });
      if (request != games.end())
        request->path = session.path;
      else if (!icons_.contains(session.gameId))
        games.push_back({session.gameId, session.name, {session.exe}, {}, {}, session.path});
    }
    for (const std::string& exe : ignored_)
      if (!icons_.contains(exe))
        apps.push_back(exe);
    const auto arrived = [this, alive = alive_](const services::Result<std::map<std::string, std::string>>& icons) {
      if (!*alive || !icons)
        return;
      for (const auto& [key, path] : icons.value())
        icons_[key] = path;
      show();
    };
    if (!games.empty())
      services().games().icons(std::move(games), arrived);
    if (!apps.empty())
      services().games().appIcons(std::move(apps), arrived);
  }

  std::string icon(const std::string& key) const
  {
    const auto found = icons_.find(key);
    return found == icons_.end() ? std::string() : found->second;
  }

  // --- showing -------------------------------------------------------------------

  void show()
  {
    const std::vector<contract::GameInfo> listed = listedGames(games_, ignored_);
    countGames_ = static_cast<int>(listed.size());
    countExcluded_ = static_cast<int>(ignored_.size());
    rows_.clear();
    excluded_.clear();
    if (tab_ == "games") {
      rows_ = gameRows(listed, running_, filterFromId(filter_), search_);
      for (GameRow& row : rows_)
        row.icon = icon(row.id);
    } else {
      const std::string wanted = services::lowerText(services::trimText(search_));
      for (const std::string& exe : ignored_)
        if (exe.find(wanted) != std::string::npos)
          excluded_.push_back({exe, icon(exe)});
    }
    listed_ = static_cast<int>(rows_.size() + excluded_.size());

    const bool filtered = !services::trimText(search_).empty() || (tab_ == "games" && filter_ != "all");
    empty_ = !loaded_ ? (error_.empty() ? "loading" : "error") : filtered ? "filtered" : "none";
    emptyText_ = empty_ == "loading"    ? "Loading games"
                 : empty_ == "error"    ? error_
                 : empty_ == "filtered" ? (tab_ == "games" ? "No games match." : "No apps match.")
                 : tab_ == "games"      ? "No games yet. Shard adds a game when you play it."
                                        : "No apps are excluded.";
    sessions_.clear();
    for (const contract::GameSessionInfo& session : running_)
      sessions_.push_back({session.name, session.exe, icon(session.gameId), session.primary && running_.size() > 1});
    handle_.DirtyAllVariables();
    runtime().requestFrame();
  }

  void showTab(const std::string& tab)
  {
    if (tab == tab_)
      return;
    tab_ = tab == "excluded" ? "excluded" : "games";
    remember("games.tab", tab_);
    search_.clear();
    show();
    find("#rows")->SetScrollTop(0);
  }

  void clearFilters()
  {
    search_.clear();
    filter_ = "all";
    remember("games.filter", filter_);
    show();
  }

  bool arrange()
  {
    const float width = std::round(page_->GetClientWidth() / runtime().scale());
    if (width <= 0)
      return false;
    Rml::Element* rows = find("#rows");
    const bool beside = width >= kOptionsBeside;
    const bool scrolls = beside && rows->GetScrollHeight() > rows->GetClientHeight() + 0.5f;
    if (beside == beside_ && scrolls == scrolls_ && placed_)
      return false;
    placed_ = true;
    beside_ = beside;
    scrolls_ = scrolls;
    dom::attribute(page_, "data-options", beside ? "beside" : "below");
    dom::flag(page_, "data-scrolls", scrolls);
    return true;
  }

  // --- changes -------------------------------------------------------------------

  const contract::GameInfo* game(const std::string& id) const
  {
    const auto found = std::find_if(games_.begin(), games_.end(), [&](const contract::GameInfo& g) { return g.id == id; });
    return found == games_.end() ? nullptr : &*found;
  }

  // For the buttons in the rows. The dialogs show their own progress.
  void run(std::vector<Work> work, std::function<void()> worked)
  {
    if (busy_)
      return;
    busy_ = true;
    handle_.DirtyVariable("busy");
    inOrder(std::move(work), [this, worked = std::move(worked), alive = alive_](const services::Status& status) {
      if (!*alive)
        return;
      busy_ = false;
      handle_.DirtyVariable("busy");
      if (status)
        worked();
      else
        toast(status.error(), ToastKind::Error);
      refresh();
    });
  }

  void excludedToast(const std::string& name)
  {
    toast(name + " excluded.", ToastKind::Ok, {"Show", [this, alive = alive_] {
                                                 if (*alive)
                                                   showTab("excluded");
                                               }});
  }

  void exclude(const std::string& id)
  {
    const contract::GameInfo* found = game(id);
    if (!found)
      return;
    const contract::GameInfo info = *found;
    run({[info](services::StatusCallback done) { services().games().remove(info, std::move(done)); }}, [this, info] { excludedToast(info.name); });
  }

  // Off the list, but not excluded: detection may bring it back.
  static std::vector<Work> removal(const contract::GameInfo& info, const std::vector<std::string>& ignored)
  {
    std::vector<Work> work = {[info](services::StatusCallback done) { services().games().remove(info, std::move(done)); }};
    for (const std::string& exe : info.executables)
      if (!contains(ignored, exe))
        work.push_back([exe](services::StatusCallback done) { services().games().unignoreExe(exe, std::move(done)); });
    return work;
  }

  void remove(const std::string& id)
  {
    if (const contract::GameInfo* found = game(id))
      run(removal(*found, ignored_), [name = found->name] { toast(name + " removed.", ToastKind::Ok); });
  }

  void restore(const std::string& exe)
  {
    run({[exe](services::StatusCallback done) { services().games().unignoreExe(exe, std::move(done)); }},
        [exe] { toast(exe + " can be detected again.", ToastKind::Ok); });
  }

  void edit(const std::string& id)
  {
    if (const contract::GameInfo* found = game(id); found && found->source == "user")
      openDialog(GameDialogOptions::Kind::Edit, *found);
  }

  void openDialog(GameDialogOptions::Kind kind, const contract::GameInfo& game = {})
  {
    using Kind = GameDialogOptions::Kind;
    GameDialogOptions options;
    options.kind = kind;
    options.owner = root();
    options.game = game;
    options.games = games_;
    options.ignored = ignored_;
    options.save = [this, kind, id = game.id, alive = alive_](const services::UserGame& draft, services::StatusCallback done) {
      const auto finished = [this, kind, draft, alive, done = std::move(done)](const services::Status& status) {
        done(status);
        if (!*alive)
          return;
        if (status && kind == Kind::Exclude)
          excludedToast(joinPrograms(draft.executables));
        else if (status)
          toast(draft.name + (kind == Kind::Add ? " added." : " saved."), ToastKind::Ok);
        refresh();
      };
      auto& games = services().games();
      if (kind == Kind::Edit) {
        games.update(id, draft, finished);
      } else if (kind == Kind::Add) {
        games.add(draft, finished);
      } else {
        std::vector<Work> work;
        for (const std::string& exe : draft.executables)
          work.push_back([exe](services::StatusCallback next) { services().games().ignoreExe(exe, std::move(next)); });
        inOrder(std::move(work), finished);
      }
    };
    options.remove = [this, game, alive = alive_](services::StatusCallback done) {
      inOrder(removal(game, *alive ? ignored_ : std::vector<std::string>{}), [this, game, alive, done = std::move(done)](const services::Status& status) {
        done(status);
        if (!*alive)
          return;
        if (status)
          toast(game.name + " removed.", ToastKind::Ok);
        refresh();
      });
    };
    openGameDialog(std::move(options));
  }

  void rowMenu(Rml::Event& event)
  {
    for (Rml::Element* e = event.GetTargetElement(); e && e != event.GetCurrentElement(); e = e->GetParentNode()) {
      if (const std::string exe = e->GetAttribute<Rml::String>("data-exe", ""); !exe.empty()) {
        openContextMenu(event, {{.label = "Restore", .icon = "rotate-ccw", .disabled = busy_, .action = [this, exe] { restore(exe); }}});
        return;
      }
      const std::string id = e->GetAttribute<Rml::String>("data-game", "");
      const contract::GameInfo* found = id.empty() ? nullptr : game(id);
      if (!found)
        continue;
      std::vector<MenuItem> items;
      if (found->source == "user") {
        items.push_back({.label = "Edit", .icon = "pencil", .disabled = busy_, .action = [this, id] { edit(id); }});
        items.push_back({.label = "Remove from the list", .icon = "trash-2", .disabled = busy_, .action = [this, id] { remove(id); }});
      }
      items.push_back({.label = "Exclude", .icon = "x", .disabled = busy_, .action = [this, id] { exclude(id); }});
      openContextMenu(event, std::move(items));
      return;
    }
  }

  // --- settings ------------------------------------------------------------------

  void showSettings()
  {
    const contract::Settings& settings = services().settings().get();
    autoRecord_ = settings.game.autoRecord;
    verbose_ = settings.game.verboseDetection;
    handle_.DirtyAllVariables();
  }

  // These apply at once, unlike the ones on the Settings page.
  void change(const std::function<void(contract::Settings&)>& edit)
  {
    contract::Settings next = services().settings().get();
    edit(next);
    if (next.game.autoRecord == services().settings().get().game.autoRecord &&
        next.game.verboseDetection == services().settings().get().game.verboseDetection)
      return;
    services().settings().save(std::move(next), [this, alive = alive_](const services::Result<contract::Settings>& result) {
      if (!*alive)
        return;
      if (!result)
        toast(result.error(), ToastKind::Error);
      showSettings();
    });
  }

  std::vector<contract::GameInfo> games_;
  std::vector<std::string> ignored_;
  std::vector<contract::GameSessionInfo> running_;
  std::map<std::string, std::string> icons_; // by game id and by program
  int request_ = 0;

  Rml::Element* page_ = nullptr;
  bool placed_ = false, beside_ = false, scrolls_ = false;

  Rml::DataModelHandle handle_;
  Rml::String tab_, filter_, search_, empty_, emptyText_, error_;
  int countGames_ = 0, countExcluded_ = 0, listed_ = 0;
  std::vector<GameRow> rows_;
  std::vector<ExcludedApp> excluded_;
  std::vector<Session> sessions_;
  bool loaded_ = false, busy_ = false, autoRecord_ = false, verbose_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace

void registerGamesPage(Runtime& runtime)
{
  runtime.addStyle("rcss/games.rcss");
  runtime.router().add("games", [] { return std::make_unique<GamesPage>(); }, {.keep = true});
}

} // namespace shard::ui::app
