// The Library: every clip with search, filters and what can be done with it,
// and the viewer beside the clips or in their place. docs/UI-DESIGN.md
// "Library". "library?clip=<id>" opens a clip, also one that is still being
// added; with play=0 it opens paused.
#include "app/app.h"
#include "app/format.h"
#include "app/pages/library/clip_cells.h"
#include "app/pages/library/clip_list.h"
#include "app/pages/library/clip_viewer.h"
#include "app/pages/library/name_field.h"
#include "app/pages/pages.h"
#include "editor/clip_export.h"
#include "editor/model.h"
#include "runtime/element_ref.h"
#include "runtime/listeners.h"
#include "runtime/runtime.h"
#include "runtime/tasks.h"
#include "services/library_query.h"
#include "widgets/dialog.h"
#include "widgets/field.h"
#include "widgets/menu.h"
#include "widgets/player.h"
#include "widgets/toast.h"

#include <RmlUi/Core/Elements/ElementFormControlInput.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <utility>
#include <vector>

namespace shard::ui::app {

namespace {

using contract::ClipRecord;
using services::Status;

// Sizes in dp, from docs/UI-DESIGN.md.
constexpr float kPaneShare = 0.34f, kPaneLeast = 420, kPaneMost = 900;
constexpr float kListLeast = 480;   // what the clips keep beside the pane
constexpr float kDockedFrom = 1120; // narrower pages show the clips or the viewer
constexpr float kSideFrom = 960;    // the facts go beside the video
constexpr float kMostOfPane = 0.6f; // a tall clip leaves room for the facts
constexpr float kResizeStep = 24;
constexpr double kSeekStep = 5;
constexpr size_t kNowhere = SIZE_MAX;

constexpr std::array<std::pair<services::ClipSource, const char*>, 5> kTabs = {{{services::ClipSource::All, "all"},
                                                                                {services::ClipSource::Clips, "clip"},
                                                                                {services::ClipSource::Recordings, "recording"},
                                                                                {services::ClipSource::Edits, "edited"},
                                                                                {services::ClipSource::Favorites, "favorites"}}};

std::string counted(size_t count, const char* one, const char* many) { return std::to_string(count) + " " + (count == 1 ? one : many); }

struct Viewed {
  Rml::String title, file, subtitle, source, error, date, length, size, resolution, fps, lag, lagCause;
  bool favorite = false, confirming = false, deleting = false, exporting = false;
};

class LibraryPage final : public View {
public:
  LibraryPage() : list_(services().system()), cells_(list_) {}
  std::string source() const override { return "rml/library.rml"; }

  void bind() override
  {
    tab_ = recall<std::string>("library.tab", "all");
    if (std::none_of(kTabs.begin(), kTabs.end(), [&](const auto& tab) { return tab_ == tab.second; }))
      tab_ = "all";
    order_ = orderFromId(recall<std::string>("library.sort", "newest"));
    cells_.rows = recall<std::string>("library.view", "grid") == "list";
    query_.game = recall<std::string>("library.game", "");
    paneWidth_ = recall("library.viewer-width", 0.f);
    expanded_ = recall("library.expanded", false);

    auto data = model("library");
    if (auto s = data.RegisterStruct<Viewed>()) {
      s.RegisterMember("title", &Viewed::title);
      s.RegisterMember("file", &Viewed::file);
      s.RegisterMember("subtitle", &Viewed::subtitle);
      s.RegisterMember("source", &Viewed::source);
      s.RegisterMember("error", &Viewed::error);
      s.RegisterMember("date", &Viewed::date);
      s.RegisterMember("length", &Viewed::length);
      s.RegisterMember("size", &Viewed::size);
      s.RegisterMember("resolution", &Viewed::resolution);
      s.RegisterMember("fps", &Viewed::fps);
      s.RegisterMember("lag", &Viewed::lag);
      s.RegisterMember("lag_cause", &Viewed::lagCause);
      s.RegisterMember("favorite", &Viewed::favorite);
      s.RegisterMember("confirming", &Viewed::confirming);
      s.RegisterMember("deleting", &Viewed::deleting);
      s.RegisterMember("exporting", &Viewed::exporting);
    }
    data.RegisterArray<std::vector<Rml::String>>();
    data.Bind("tab", &tab_);
    data.Bind("count_all", &counts_[0]);
    data.Bind("count_clips", &counts_[1]);
    data.Bind("count_recordings", &counts_[2]);
    data.Bind("count_edits", &counts_[3]);
    data.Bind("count_favorites", &counts_[4]);
    data.Bind("search", &search_);
    data.Bind("game", &query_.game);
    data.Bind("games", &games_);
    data.Bind("sort", &sort_);
    data.Bind("view", &view_);
    data.Bind("selected", &selected_);
    data.Bind("selected_text", &selectedText_);
    data.Bind("selected_favorite", &selectedFavorite_);
    data.Bind("listed", &listed_);
    data.Bind("summary", &summary_);
    data.Bind("empty", &empty_);
    data.Bind("empty_text", &emptyText_);
    data.Bind("empty_keys", &emptyKeys_);
    data.Bind("importing", &importing_);
    data.Bind("layout", &layout_);
    data.Bind("has_previous", &hasPrevious_);
    data.Bind("has_next", &hasNext_);
    data.Bind("position_text", &positionText_);
    data.Bind("export_busy", &exportBusy_);
    data.Bind("export_text", &exportText_);
    data.Bind("export_percent", &exportPercent_);
    data.Bind("viewer", &v_);

    auto action = [&](const char* name, std::function<void(const Rml::VariantList&)> run) {
      data.BindEventCallback(name, [run = std::move(run)](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { run(a); });
    };
    auto text = [](const Rml::VariantList& a) { return a.empty() ? Rml::String() : a[0].Get<Rml::String>(); };
    action("show_tab", [this, text](const auto& a) { showTab(text(a)); });
    action("set_game", [this, text](const auto& a) { setGame(text(a)); });
    action("set_sort", [this, text](const auto& a) { setOrder(orderFromId(text(a))); });
    action("sort_by", [this, text](const auto& a) {
      const std::string column = text(a);
      setOrder(column != "date" ? orderFromId(column) : order_ == ClipOrder::Newest ? ClipOrder::Oldest : ClipOrder::Newest);
    });
    action("set_view", [this, text](const auto& a) { setRows(text(a) == "list"); });
    action("clear_filters", [this](const auto&) { clearFilters(); });
    action("import", [this](const auto&) { importMedal(); });
    action("favorite_selected", [this](const auto&) { setFavorite(selectedIds_, !selectedFavorite_); });
    action("delete_selected", [this](const auto&) { askDelete(selectedIds_, false); });
    action("clear_selection", [this](const auto&) { clearSelection(); });
    action("back", [this](const auto&) { closeViewer(); });
    action("close", [this](const auto&) { closeViewer(); });
    action("move", [this](const auto& a) { move(a.empty() ? 1 : a[0].template Get<int>()); });
    action("expand", [this](const auto&) {
      expanded_ = !expanded_;
      remember("library.expanded", expanded_);
      runtime().requestFrame();
    });
    action("favorite", [this](const auto&) { setFavorite({viewer_->clip().id}, !v_.favorite); });
    action("edit", [this](const auto&) { edit(viewer_->clip().id); });
    action("export", [this](const auto&) { startExport(viewer_->clip().id); });
    action("cancel_export", [](const auto&) {
      if (editor::ClipExport* running = editor::runningExport())
        running->cancel();
    });
    action("copy", [this](const auto&) { copyFile(viewer_->clip().id); });
    action("delete", [this](const auto&) { askDelete({viewer_->clip().id}, true); });
    action("delete_cancel", [this](const auto&) { cancelDelete(); });
    action("delete_confirm", [this](const auto&) { confirmDelete(); });
    action("rename", [this](const auto&) { rename(viewer_->clip().id, NameEdit::Place::File); });
    action("folder", [this](const auto&) { showInFolder(viewer_->clip().id); });
    action("open_externally", [this](const auto&) { openExternally(viewer_->clip().id); });
    handle_ = data.GetModelHandle();

    // Several changes in a row, as when many clips are deleted, are one for
    // the list.
    auto& library = services().library();
    keep(library.changed.subscribe([this] {
      listStale_ = true;
      runtime().requestFrame();
    }));
    keep(library.importProgress.subscribe([this](const contract::LibraryImportProgress& progress) {
      importText_ = "Importing " + std::to_string(progress.completed) + " of " + std::to_string(progress.total);
      showEmpty();
    }));
    keep(services().settings().changed.subscribe([this](const auto&) { showEmpty(); }));
    keep(runtime().onFrame([this] { return frame(); }));
    export_ = std::make_unique<editor::ClipExport>(
        runtime(), [this] { return visible_ ? root() : nullptr; }, [this] { showExport(); });
  }

  void mounted() override
  {
    page_ = find("#library");
    body_ = find("#library-body");
    clipList_ = find("#library-list");
    pane_ = find("#viewer");
    paneLayout_ = find(".viewer__layout");
    mediaBox_ = find("#viewer-media");
    grid_ = GridElement::from(find("#clips"));
    player_ = PlayerElement::from(find("#viewer-player"));
    controls_ = player_->QuerySelector(".player__controls");
    viewer_ = std::make_unique<ClipViewer>(runtime(), *player_);
    grid_->setSource(&cells_);

    on("#search", "change", [this](Rml::Event& e) {
      search_ = e.GetParameter<Rml::String>("value", "");
      userMoved();
      rebuild(true);
    });
    on(grid_, "change", [this](Rml::Event&) { selectionChanged(); });
    on(grid_, "activate", [this](Rml::Event& e) {
      const size_t index = static_cast<size_t>(e.GetParameter("index", 0));
      if (index < list_.size())
        open(list_[index].id, true);
    });
    on(grid_, "click", [this](Rml::Event& e) { cellClicked(e); });
    on(grid_, "dblclick", [this](Rml::Event& e) {
      const Rml::Element* part = e.GetTargetElement();
      while (part && part != grid_ && !part->IsClassSet("clip__title"))
        part = part->GetParentNode();
      if (part && part != grid_)
        rename(list_[grid_->indexOf(e.GetTargetElement())].id, NameEdit::Place::Card);
    });
    on(".viewer__title", "dblclick", [this](Rml::Event&) { rename(viewer_->clip().id, NameEdit::Place::Title); });
    on(".viewer__filename", "dblclick", [this](Rml::Event&) { rename(viewer_->clip().id, NameEdit::Place::File); });
    on(grid_, "dragstart", [this](Rml::Event& e) { dragOut(e); });
    on(grid_, "contextmenu", [this](Rml::Event& e) { gridMenu(e); });
    on(player_, "contextmenu", [this](Rml::Event& e) {
      openContextMenu(e, {{.label = "Copy playback report", .icon = "copy", .action = [this] { viewer_->copyReport(); }}});
    });

    Rml::Element* split = find("#viewer-split");
    on(split, "drag", [this](Rml::Event& e) {
      setPaneWidth((page_->GetAbsoluteLeft() + page_->GetClientWidth() - e.GetParameter("mouse_x", 0.f)) / runtime().scale());
    });
    on(split, "dragend", [this](Rml::Event&) { remember("library.viewer-width", paneWidth_); });
    on(split, "dblclick", [this](Rml::Event&) {
      paneWidth_ = 0;
      remember("library.viewer-width", paneWidth_);
      runtime().requestFrame();
    });
    on(split, "keydown", [this](Rml::Event& e) {
      const int key = e.GetParameter("key_identifier", 0);
      if (key != Rml::Input::KI_LEFT && key != Rml::Input::KI_RIGHT)
        return;
      setPaneWidth(shownPane_ + (key == Rml::Input::KI_LEFT ? kResizeStep : -kResizeStep));
      remember("library.viewer-width", paneWidth_);
      e.StopPropagation();
    });
    addShortcuts();

    // Headings like "Today" change at midnight.
    minute_ = runtime::every(60, [this] { listStale_ = true; });
    rebuild(true);
    grid_->Focus();
    followRoute();
  }

  void unmounted() override
  {
    runtime::cancelTimer(std::exchange(minute_, 0));
    *alive_ = false;
    viewer_.reset();
    export_.reset();
    grid_->setSource(nullptr);
  }

  void paramsChanged() override
  {
    // "Library" in the sidebar, while a clip covers the list.
    if (param("clip").empty() && layout_ == "full")
      closeViewer();
    followRoute();
  }

  // The file is closed while the page is out of sight, so that the editor can
  // rename it.
  void suspended() override
  {
    leaveName();
    visible_ = false;
    player_->setFullscreen(false);
    cancelDelete();
    if (viewer_->isOpen()) {
      viewer_->play(false);
      viewer_->release();
    }
  }
  void resumed() override
  {
    visible_ = true;
    if (listStale_)
      rebuild();
    viewer_->restore();
    focusPage();
    followRoute();
  }

  // An export goes on while another page is open. Quitting would end it.
  bool mayLeave(Leaving why, std::function<void()> leave) override
  {
    return why == Leaving::Page || export_->mayLeave(why, std::move(leave));
  }

private:
  void dirty() { handle_.DirtyAllVariables(); }

  const ClipRecord* record(const std::string& id) const
  {
    const auto& clips = services().library().clips();
    const auto it = std::find_if(clips.begin(), clips.end(), [&](const ClipRecord& clip) { return clip.id == id; });
    return it == clips.end() ? nullptr : &*it;
  }

  // What the keys work on: several selected clips, the open one, or the
  // selected one.
  std::vector<std::string> targets() const
  {
    if (viewer_->isOpen() && (selectedIds_.size() < 2 || layout_ == "full"))
      return {viewer_->clip().id};
    return selectedIds_;
  }
  std::string target() const
  {
    const std::vector<std::string> ids = targets();
    return ids.size() == 1 ? ids[0] : std::string();
  }

  // --- route -------------------------------------------------------------------

  void followRoute()
  {
    wanted_ = param("clip");
    wantedPlays_ = param("play") != "0";
    // Coming back here later should not open it once more.
    setParams({});
    openWanted();
  }

  // A clip that was just exported may reach the library after the link to it.
  void openWanted()
  {
    if (wanted_.empty() || !record(wanted_))
      return;
    const std::string id = std::exchange(wanted_, {});
    if (list_.indexOf(id) == list_.size())
      clearFilters();
    open(id, wantedPlays_);
  }

  // The user did something else since the link.
  void userMoved() { wanted_.clear(); }

  // --- the list ----------------------------------------------------------------

  // `fresh`: the user asked for other clips or another order, so it starts at
  // the top. Otherwise what is on screen stays where it is.
  void rebuild(bool fresh = false)
  {
    listStale_ = false;
    const auto& library = services().library();
    const auto& clips = library.clips();
    const services::ClipCounts counts = services::countClips(clips);
    counts_ = {counts.all, counts.clips, counts.recordings, counts.edits, counts.favorites};
    games_ = services::clipGames(clips);
    if (library.loaded() && std::find(games_.begin(), games_.end(), query_.game) == games_.end())
      query_.game.clear();
    query_.search = search_;
    for (const auto& [source, id] : kTabs)
      if (tab_ == id)
        query_.source = source;
    sort_ = orderId(order_);
    view_ = cells_.rows ? "list" : "grid";

    // Places and selection are kept by clip, whatever its position becomes.
    const auto idAt = [this](size_t index) { return index < list_.size() ? list_[index].id : std::string(); };
    const auto placeOf = [this](const std::string& id) {
      const size_t index = id.empty() ? list_.size() : list_.indexOf(id);
      return index < list_.size() ? index : kNowhere;
    };
    std::optional<GridPlace> place = fresh ? std::nullopt : grid_->placeOnScreen();
    const std::string placed = place ? idAt(place->index) : std::string(), active = idAt(grid_->active());
    const size_t viewed = placeOf(viewer_->clip().id);

    if (list_.build(clips, query_, order_, nowMs())) {
      if (place)
        place->index = placeOf(placed);
      grid_->refresh(place && place->index != kNowhere ? place : std::nullopt);
      std::erase_if(selectedIds_, [&](const std::string& id) { return placeOf(id) == kNowhere; });
      std::vector<size_t> selected;
      for (const std::string& id : selectedIds_)
        selected.push_back(placeOf(id));
      if (const size_t index = placeOf(active); index != kNowhere)
        grid_->setActive(index, false);
      grid_->select(selected);
      if (fresh) {
        grid_->SetScrollTop(0);
        if (const size_t index = placeOf(viewer_->clip().id); index != kNowhere)
          grid_->scrollToItem(index);
      }
    } else {
      grid_->refill();
    }
    listed_ = static_cast<int>(list_.size());
    summary_ = counted(list_.size(), "clip", "clips") + ", " + bytesShort(list_.bytes());
    showSelection();
    showEmpty();
    followClip(viewed);
    openWanted();
    dirty();
  }

  // The open clip after the library changed: other facts, or gone. Then the
  // one that took its place in the list is next.
  void followClip(size_t place)
  {
    if (!viewer_->isOpen())
      return;
    if (const ClipRecord* clip = record(viewer_->clip().id)) {
      viewer_->update(*clip);
      showViewer();
    } else if (place == kNowhere || list_.size() == 0) {
      closeViewer();
    } else {
      open(list_[std::min(place, list_.size() - 1)].id, viewer_->playing());
    }
  }

  void showTab(const std::string& tab)
  {
    userMoved();
    tab_ = tab;
    remember("library.tab", tab_);
    rebuild(true);
  }
  void setGame(const std::string& game)
  {
    userMoved();
    query_.game = game;
    remember("library.game", game);
    rebuild(true);
  }
  void setOrder(ClipOrder order)
  {
    order_ = order;
    remember("library.sort", orderId(order));
    rebuild(true);
  }
  void clearFilters()
  {
    search_.clear();
    query_.game.clear();
    remember("library.game", "");
    tab_ = "all";
    remember("library.tab", tab_);
    rebuild(true);
  }
  void setRows(bool rows)
  {
    if (rows == cells_.rows)
      return;
    const std::optional<GridPlace> place = grid_->placeOnScreen();
    cells_.rows = rows;
    view_ = rows ? "list" : "grid";
    remember("library.view", view_);
    // Rows have other parts than cards, so the cells are made anew.
    grid_->SetAttribute("mode", view_);
    grid_->refresh(place);
    dirty();
  }

  void showEmpty()
  {
    emptyKeys_.clear();
    const auto& library = services().library();
    if (!library.loaded()) {
      empty_ = "loading";
      emptyText_ = "Loading clips";
    } else if (importing_) {
      empty_ = "none";
      emptyText_ = importText_;
    } else if (library.clips().empty()) {
      empty_ = "none";
      emptyText_ = "No clips yet.";
      for (const contract::HotkeyEntry& hotkey : services().settings().get().hotkeys)
        if (hotkey.action == "save_clip" && emptyKeys_.empty())
          emptyKeys_ = hotkey.accelerator;
      if (emptyKeys_.empty())
        emptyText_ += " Save one on the Capture page.";
    } else if (!search_.empty() || !query_.game.empty()) {
      empty_ = "filtered";
      emptyText_ = "No clips match.";
    } else {
      empty_ = "tab";
      emptyText_ = tab_ == "recording"   ? "No recordings yet."
                   : tab_ == "edited"    ? "No edits yet. Exports from the editor show up here."
                   : tab_ == "favorites" ? "No favorites yet. The star on a clip keeps it from being deleted automatically."
                                         : "No clips yet.";
    }
    dirty();
  }

  void importMedal()
  {
    if (importing_)
      return;
    importing_ = true;
    importText_ = "Choose the folder with your Medal clips.";
    showEmpty();
    services().library().importFolder(services::ImportFolder::MedalClips, [this, alive = alive_](services::Result<contract::LibraryImportResult> result) {
      if (!*alive)
        return;
      importing_ = false;
      showEmpty();
      if (!result)
        toast(result.error(), ToastKind::Error);
      else if (!result->cancelled)
        toast("Imported " + counted(static_cast<size_t>(result->imported), "clip", "clips") +
                  (result->skipped > 0 ? ", skipped " + std::to_string(result->skipped) : "") + ".",
              result->errors.empty() ? ToastKind::Ok : ToastKind::Error);
    });
  }

  // --- selection ---------------------------------------------------------------

  void selectionChanged()
  {
    userMoved();
    selectedIds_.clear();
    for (const size_t index : grid_->selection())
      selectedIds_.push_back(list_[index].id);
    if (!confirming_.empty() && (selectedIds_.size() != 1 || selectedIds_[0] != confirming_))
      cancelDelete();
    if (viewer_->isOpen() && selectedIds_.size() == 1 && selectedIds_[0] != viewer_->clip().id)
      open(selectedIds_[0], viewer_->playing());
    showSelection();
  }

  void showSelection()
  {
    selected_ = static_cast<int>(selectedIds_.size());
    double bytes = 0;
    bool favorites = !selectedIds_.empty();
    for (const std::string& id : selectedIds_)
      if (const size_t index = list_.indexOf(id); index < list_.size()) {
        bytes += list_[index].sizeBytes;
        favorites = favorites && list_[index].protectedClip;
      }
    selectedFavorite_ = favorites;
    selectedText_ = std::to_string(selected_) + " selected, " + bytesShort(bytes);
    dirty();
  }

  void clearSelection()
  {
    grid_->select({});
    selectedIds_.clear();
    showSelection();
    grid_->Focus();
  }

  void selectOnly(const std::string& id, bool scroll)
  {
    const size_t index = list_.indexOf(id);
    if (index == list_.size())
      return;
    grid_->select({index});
    grid_->setActive(index, scroll);
    selectedIds_ = {id};
    showSelection();
  }

  // --- the viewer --------------------------------------------------------------

  void open(const std::string& id, bool play)
  {
    const ClipRecord* clip = record(id);
    if (!clip)
      return;
    userMoved();
    if (cells_.name.id != id)
      leaveName();
    if (confirming_ != id)
      cancelDelete();
    if (viewer_->isOpen() && viewer_->clip().id == id) {
      if (play)
        viewer_->play(true);
    } else {
      v_.error.clear();
      viewer_->show(*clip, play);
    }
    if (selectedIds_ != std::vector{id})
      selectOnly(id, true);
    showViewer();
    runtime().requestFrame();
  }

  void closeViewer()
  {
    if (!viewer_->isOpen())
      return;
    leaveName();
    cancelDelete();
    player_->setFullscreen(false);
    viewer_->close();
    arrange();
    focusPage();
    dirty();
  }

  void move(int by)
  {
    const size_t index = viewer_->isOpen() ? list_.indexOf(viewer_->clip().id) : list_.size();
    if (index == list_.size() || (by < 0 && index == 0) || (by > 0 && index + 1 == list_.size()))
      return;
    open(list_[by < 0 ? index - 1 : index + 1].id, viewer_->playing());
  }

  void showViewer()
  {
    if (!viewer_->isOpen())
      return;
    const ClipRecord& clip = viewer_->clip();
    const std::string kind = clip.source == "edited" ? "Edit" : services::clipSourceName(clip);
    v_.title = list_.title(clip);
    v_.file = services::clipFileName(clip);
    v_.subtitle = list_.titleIsGame(clip) ? kind : services::clipDisplayName(clip) + " \xc2\xb7 " + kind;
    v_.source = clip.source;
    v_.favorite = clip.protectedClip != 0;
    const std::string age = services::relativeAge(nowMs() - clip.createdAt);
    v_.date = list_.dateTime(clip.createdAt) + (age.empty() ? "" : " (" + age + ")");
    v_.length = clock(clip.durationMs / 1000);
    v_.size = bytesShort(clip.sizeBytes);
    v_.resolution = clip.width && clip.height && *clip.width > 0
                        ? std::to_string(static_cast<int>(*clip.width)) + " \xc3\x97 " + std::to_string(static_cast<int>(*clip.height))
                        : "";
    v_.fps = clip.fps && *clip.fps > 0 ? std::to_string(std::lround(*clip.fps)) + " fps" : "";
    v_.lag = services::clipLagText(clip).empty()
                 ? ""
                 : std::to_string(std::llround(clip.lag->lagged + clip.lag->skipped)) + ", " + services::perfCauseLabel(clip.lag->cause);
    v_.lagCause = clip.lag ? clip.lag->cause : "";
    v_.confirming = confirmInViewer_ && confirming_ == clip.id;
    v_.deleting = deleting_ == clip.id;

    const size_t index = list_.indexOf(clip.id);
    const bool listed = index < list_.size();
    hasPrevious_ = listed && index > 0;
    hasNext_ = listed && index + 1 < list_.size();
    positionText_ = listed ? std::to_string(index + 1) + " of " + std::to_string(list_.size()) : "";
    showExport();
  }

  void setPaneWidth(float width)
  {
    paneWidth_ = std::clamp(width, kPaneLeast, std::max(kPaneLeast, std::min(kPaneMost, pageWidth_ - kListLeast)));
    runtime().requestFrame();
  }

  void focusPage()
  {
    // What has the focus gets the keys first, and the clips want the arrows.
    if (layout_ == "full")
      player_->QuerySelector(".player__stage")->Focus();
    else
      grid_->Focus();
  }

  // Where the viewer goes at this size. True when that changed.
  bool arrange()
  {
    const float scale = runtime().scale();
    const float width = page_->GetClientWidth() / scale;
    if (width <= 0)
      return false;
    pageWidth_ = width;
    const bool narrow = width < kDockedFrom;
    dom::flag(page_, "data-narrow", narrow);
    const std::string layout = !viewer_->isOpen() ? "closed" : narrow || expanded_ ? "full" : "docked";
    bool changed = layout != layout_;
    if (changed) {
      const bool swapped = (layout == "full") != (layout_ == "full");
      layout_ = layout;
      dom::attribute(page_, "data-viewer", layout);
      if (swapped)
        focusPage();
      dirty();
    }
    if (layout != "full") {
      const float list = clipList_->GetClientWidth() / scale;
      dom::attribute(clipList_, "data-columns", list >= 1040 ? "4" : list >= 900 ? "3" : list >= 680 ? "2" : "1");
      // The scroll bar takes its room from the margin, so that the clips end
      // where the bar above them does.
      const bool scrolls = grid_->GetScrollHeight() > grid_->GetClientHeight() + 1;
      changed |= scrolls != grid_->HasAttribute("data-scrolls");
      dom::flag(grid_, "data-scrolls", scrolls);
    }
    if (layout == "closed")
      return changed;

    const float wanted = paneWidth_ > 0 ? paneWidth_ : width * kPaneShare;
    shownPane_ = std::floor(std::clamp(wanted, kPaneLeast, std::max(kPaneLeast, std::min(kPaneMost, width - kListLeast))));
    if (layout == "docked")
      changed |= dom::setPixels(pane_, Rml::PropertyId::Width, shownPane_ * scale);
    else
      pane_->RemoveProperty(Rml::PropertyId::Width);

    const bool side = layout == "full" && width >= kSideFrom;
    dom::attribute(paneLayout_, "data-side", side ? "true" : "false");
    if (side) {
      mediaBox_->RemoveProperty(Rml::PropertyId::Height);
      return changed;
    }
    // As high as the picture needs, with the controls below it.
    const ClipRecord& clip = viewer_->clip();
    const float ratio = clip.width && clip.height && *clip.width > 0 ? static_cast<float>(*clip.height) / static_cast<float>(*clip.width) : 0.5625f;
    const float controls = controls_->GetOffsetHeight() / scale;
    const float most = body_->GetClientHeight() / scale * kMostOfPane - controls;
    const float picture = std::max(120.f, std::min((layout == "docked" ? shownPane_ : width) * ratio, most));
    changed |= dom::setPixels(mediaBox_, Rml::PropertyId::Height, std::round((picture + controls) * scale));
    return changed;
  }

  // --- actions -----------------------------------------------------------------

  void edit(const std::string& id)
  {
    if (!id.empty() && !afterRename([this, id] { edit(id); }))
      runtime().router().go("editor", {{"clip", id}});
  }

  // Next to the clip it is about.
  void failed(const std::string& id, const std::string& error)
  {
    if (viewer_->isOpen() && viewer_->clip().id == id)
      v_.error = error;
    else
      cells_.errors[id] = error;
    grid_->refill();
    dirty();
  }
  void forget(const std::string& id)
  {
    if (viewer_->isOpen() && viewer_->clip().id == id)
      v_.error.clear();
    cells_.errors.erase(id);
  }

  void setFavorite(const std::vector<std::string>& ids, bool favorite)
  {
    const std::vector<std::string> all = ids; // the selection may change on the way
    for (const std::string& id : all) {
      forget(id);
      services().library().setFavorite(id, favorite, [this, id, alive = alive_](const Status& status) {
        if (*alive && !status)
          failed(id, status.error());
      });
    }
  }

  void copyFile(const std::string& id)
  {
    if (!id.empty() && !afterRename([this, id] { copyFile(id); }))
      services().library().copyFile(id, [](const Status& status) {
        if (status)
          toast("File copied.");
        else
          toast(status.error(), ToastKind::Error);
      });
  }

  // The other player makes its own sound.
  void openExternally(const std::string& id)
  {
    viewer_->play(false);
    if (!afterRename([this, id] { openExternally(id); }))
      services().library().openExternally(id);
  }
  void showInFolder(const std::string& id)
  {
    if (!afterRename([this, id] { showInFolder(id); }))
      services().library().revealInFolder(id);
  }

  bool exportUses(const std::string& id)
  {
    const editor::ClipExport* running = editor::runningExport();
    if (!running || running->clip() != id)
      return false;
    toast("This clip is being exported. Cancel the export first.");
    return true;
  }

  // --- renaming ----------------------------------------------------------------
  //
  // The name becomes a field where it stands. Enter takes what was typed, and
  // so does a click elsewhere; Esc does not.

  void rename(const std::string& id, NameEdit::Place place)
  {
    const ClipRecord* clip = record(id);
    if (!clip || exportUses(id))
      return;
    leaveName();
    cancelDelete();
    forget(id);
    const std::string name = ClipList::stem(*clip);
    cells_.name = {.place = place, .id = id, .name = name, .text = name};
    ++names_;
    if (const size_t index = list_.indexOf(id); place == NameEdit::Place::Card && index < list_.size())
      grid_->scrollToItem(index);
    selectName_ = true;
    showName();
    showViewer(); // without its old error
  }

  void showName()
  {
    const NameEdit& name = cells_.name;
    grid_->refill();
    showNameField(find(".viewer__title"), name.place == NameEdit::Place::Title ? &name : nullptr);
    showNameField(find(".viewer__filename"), name.place == NameEdit::Place::File ? &name : nullptr);
    nameMissing_ = 0;
    runtime().requestFrame();
  }

  // The field exists once its card has been laid out, and cards are made anew
  // when the list changes. True until it is there.
  bool followName()
  {
    if (!cells_.name || nameField_)
      return false;
    auto* input = dynamic_cast<Rml::ElementFormControlInput*>(page_->QuerySelector(".rename__input"));
    if (!input || !input->IsVisible(true) || input->GetBox().GetSize().x <= 0) {
      // Its card was scrolled away: that is leaving it, too.
      if (++nameMissing_ > 10)
        leaveName();
      return true;
    }
    nameMissing_ = 0;
    nameField_ = input;
    nameListeners_.clear();
    nameListeners_.add(input, "change", [this](Rml::Event& e) {
      cells_.name.text = e.GetParameter<Rml::String>("value", "");
      const std::string typed = cells_.name.typed(); // an empty field says enough by itself
      if (const std::string problem = typed.empty() ? "" : nameProblem(typed); problem != cells_.name.problem) {
        cells_.name.problem = problem;
        showName();
      }
    });
    // Afterwards, because the field goes away.
    const auto later = [this](void (LibraryPage::*run)()) {
      runtime::post([this, run, edit = names_, alive = alive_] {
        if (*alive && edit == names_ && cells_.name)
          (this->*run)();
      });
    };
    nameListeners_.add(input, "keydown", [later](Rml::Event& e) {
      const int key = e.GetParameter("key_identifier", 0);
      if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER)
        later(&LibraryPage::enterName);
    });
    nameListeners_.add(input, "blur", [later](Rml::Event&) { later(&LibraryPage::nameLeft); });
    input->Focus();
    const int end = static_cast<int>(Rml::StringUtilities::LengthUTF8(cells_.name.text));
    if (std::exchange(selectName_, false))
      input->Select();
    else
      input->SetSelectionRange(end, end);
    return true;
  }

  void closeName()
  {
    cells_.name = {};
    showName();
    focusPage();
  }

  // Enter: a name that does not work stays in the field.
  void enterName()
  {
    NameEdit& name = cells_.name;
    if (name.saving)
      return;
    const std::string typed = name.typed();
    if (typed.empty() || typed == name.name) {
      closeName();
      return;
    }
    if (!name.problem.empty())
      return;
    name.saving = true;
    showName();
    saveName(name.id, typed, names_);
  }

  // The user went on with something else: it is taken or not, but the field
  // does not stay. An answer that is on its way closes it.
  void leaveName()
  {
    if (!cells_.name || cells_.name.saving)
      return;
    const NameEdit left = std::exchange(cells_.name, {});
    showName();
    const std::string typed = left.typed();
    if (typed.empty() || typed == left.name)
      return;
    if (left.problem.empty())
      saveName(left.id, typed, 0);
    else
      failed(left.id, left.problem);
  }

  // `edit`: the field that waits for the answer, 0 when it is gone.
  void saveName(const std::string& id, const std::string& name, int edit)
  {
    const auto shown = [this, id] { return viewer_->isOpen() && viewer_->clip().id == id; };
    if (shown())
      viewer_->release(); // Windows does not rename open files
    ++saving_;
    services().library().rename(id, name, [this, id, edit, shown, alive = alive_](services::Result<ClipRecord> result) {
      if (!*alive)
        return;
      --saving_;
      if (shown()) {
        if (result)
          viewer_->update(result.value());
        if (visible_)
          viewer_->restore();
        showViewer();
      }
      const bool waiting = edit == names_ && cells_.name.saving;
      if (waiting && result) {
        closeName();
      } else if (waiting) {
        cells_.name.saving = false;
        cells_.name.problem = result.error();
        showName();
      } else if (!result) {
        failed(id, result.error());
      }
      if (saving_ == 0)
        for (const auto& next : std::exchange(afterRename_, {}))
          next();
    });
  }

  // Cards that are made anew take the focus from their field, too. Then there
  // is a new one soon.
  void nameLeft()
  {
    if (nameField_)
      leaveName();
  }

  // What works with the file waits until it has its new name. False when
  // there is nothing to wait for.
  bool afterRename(std::function<void()> next)
  {
    leaveName();
    if (saving_ == 0)
      return false;
    afterRename_.push_back(std::move(next));
    return true;
  }

  // --- deleting ----------------------------------------------------------------

  // One clip asks in its card or, from the viewer, there. Several ask once.
  void askDelete(const std::vector<std::string>& ids, bool inViewer)
  {
    if (ids.empty() || !deleting_.empty())
      return;
    if (ids.size() > 1) {
      const bool windows = services().system().platform() == "windows";
      confirm({.title = "Delete " + std::to_string(ids.size()) + " clips?",
               .text = windows ? "The files go to the recycle bin." : "The files go to the trash.",
               .confirm = "Delete",
               .danger = true,
               .owner = root()},
              [this, ids](Answer answer) {
                if (answer == Answer::Confirm)
                  removeAll(ids);
              });
      return;
    }
    const std::string id = ids[0];
    if (exportUses(id))
      return;
    leaveName();
    cancelDelete();
    forget(id);
    confirming_ = id;
    confirmInViewer_ = inViewer || layout_ == "full";
    if (!confirmInViewer_) {
      cells_.confirming = id;
      if (const size_t index = list_.indexOf(id); index < list_.size())
        grid_->scrollToItem(index);
      grid_->refill();
    }
    showViewer();
    dirty();
    focusConfirm_ = true;
    runtime().requestFrame();
  }

  void cancelDelete()
  {
    if (confirming_.empty() || !deleting_.empty())
      return;
    const bool focused = focusConfirm_ || confirmFocused();
    confirming_.clear();
    cells_.confirming.clear();
    focusConfirm_ = false;
    grid_->refill();
    showViewer();
    if (focused)
      focusPage();
    dirty();
  }

  bool confirmFocused() const
  {
    const Rml::Element* focus = runtime().context().GetFocusElement();
    for (const Rml::Element* e = focus; e; e = const_cast<Rml::Element*>(e)->GetParentNode())
      if (e->GetAttribute<Rml::String>("data-shard-slot", "") == "clip-delete-confirmation")
        return true;
    return false;
  }

  void confirmDelete()
  {
    if (confirming_.empty() || !deleting_.empty())
      return;
    deleting_ = confirming_;
    cells_.deleting = cells_.confirming;
    grid_->refill();
    showViewer();
    dirty();
    if (viewer_->isOpen() && viewer_->clip().id == deleting_)
      viewer_->release();
    const size_t place = list_.indexOf(deleting_);
    services().library().remove(deleting_, [this, place, alive = alive_](const Status& status) {
      if (!*alive)
        return;
      const std::string id = std::exchange(deleting_, {});
      confirming_.clear();
      cells_.confirming.clear();
      cells_.deleting.clear();
      if (!status) {
        viewer_->restore();
        failed(id, status.error());
      }
      rebuild();
      // The keyboard goes on where the clip was.
      if (status && !viewer_->isOpen() && list_.size() > 0)
        selectOnly(list_[std::min(place, list_.size() - 1)].id, false);
      showViewer();
      if (visible_)
        focusPage();
      dirty();
    });
  }

  void removeAll(const std::vector<std::string>& ids)
  {
    struct Count {
      size_t left = 0, failed = 0;
      std::string error;
    };
    auto count = std::make_shared<Count>();
    count->left = ids.size();
    for (const std::string& id : ids) {
      const bool shown = viewer_->isOpen() && viewer_->clip().id == id;
      if (shown)
        viewer_->release();
      services().library().remove(id, [this, count, shown, alive = alive_](const Status& status) {
        if (!status) {
          ++count->failed;
          count->error = status.error();
        }
        if (*alive && shown && !status)
          viewer_->restore();
        if (--count->left == 0 && count->failed > 0)
          toast(counted(count->failed, "clip was", "clips were") + " not deleted. " + count->error, ToastKind::Error);
      });
    }
  }

  // --- export ------------------------------------------------------------------

  // The whole clip with all its sound, as the export settings say.
  void startExport(const std::string& id)
  {
    if (afterRename([this, id] { startExport(id); }))
      return;
    const ClipRecord* clip = record(id);
    if (!clip || editor::runningExport() || preparing_)
      return;
    forget(id);
    preparing_ = true;
    services().library().audioTracks(id, [this, clip = *clip, alive = alive_](services::Result<std::vector<contract::AudioTrackInfo>> tracks) {
      if (!*alive)
        return;
      preparing_ = false;
      if (tracks)
        export_->start(clip, editor::toPlan(editor::createState(clip.durationMs / 1000, tracks.value())));
      else
        failed(clip.id, tracks.error());
    });
  }

  void showExport()
  {
    const editor::ClipExport* running = editor::runningExport(); // the editor may have left one, too
    exportBusy_ = running != nullptr;
    v_.exporting = exportBusy_ && viewer_ && viewer_->isOpen();
    if (v_.exporting) {
      const ClipRecord* other = running->clip() == viewer_->clip().id ? nullptr : record(running->clip());
      exportText_ = other ? list_.title(*other) + ": " + running->text() : running->text();
      exportPercent_ = running->percent();
    }
    dirty();
  }

  // --- mouse and keys ----------------------------------------------------------

  void cellClicked(Rml::Event& event)
  {
    Rml::Element* button = event.GetTargetElement();
    while (button && button != grid_ && !button->HasAttribute("data-action"))
      button = button->GetParentNode();
    const size_t index = button && button != grid_ ? grid_->indexOf(button) : list_.size();
    if (index >= list_.size())
      return;
    const std::string id = list_[index].id;
    const std::string action = button->GetAttribute<Rml::String>("data-action", "");
    if (action == "play") {
      open(id, true);
    } else if (action == "favorite") {
      setFavorite({id}, !list_[index].protectedClip);
    } else if (action == "delete-cancel" || action == "delete-confirm") {
      // Afterwards, because the button itself goes away.
      runtime::post([this, yes = action == "delete-confirm", alive = alive_] {
        if (*alive && yes)
          confirmDelete();
        else if (*alive)
          cancelDelete();
      });
    } else if (action == "menu") {
      if (!grid_->isSelected(index))
        choose(index);
      openMenu({.anchor = button, .align = Align::End, .label = "Clip"}, menuItems());
    }
  }

  // As a click on the card would.
  void choose(size_t index)
  {
    grid_->select({index});
    grid_->setActive(index);
    selectionChanged();
  }

  void dragOut(Rml::Event& event)
  {
    const size_t index = grid_->indexOf(event.GetTargetElement());
    if (index >= list_.size() || event.GetTargetElement() == nameField_.get())
      return;
    dragClipOut(runtime(), list_[index].id);
  }

  void gridMenu(Rml::Event& event)
  {
    if (event.GetTargetElement() == nameField_.get())
      return;
    if (event.GetTargetElement() != grid_ || !Overlays::get().keyboardInUse()) {
      if (grid_->indexOf(event.GetTargetElement()) < list_.size())
        openContextMenu(event, menuItems());
      return;
    }
    const size_t index = grid_->active();
    if (index >= list_.size())
      return;
    if (!grid_->isSelected(index))
      choose(index);
    grid_->scrollToItem(index);
    if (Rml::Element* cell = find(".grid__cell[data-active]"))
      openMenu({.anchor = cell, .label = "Clip"}, menuItems());
  }

  // For the selected clips.
  std::vector<MenuItem> menuItems()
  {
    const std::vector<std::string> ids = selectedIds_;
    if (ids.empty())
      return {};
    const std::string id = ids[0];
    const bool on = !selectedFavorite_;
    MenuItem favorite{.label = on ? "Favorite" : "Remove from favorites", .icon = on ? "star" : "star-filled"};
    favorite.action = [this, ids, on] { setFavorite(ids, on); };
    MenuItem remove{.label = ids.size() > 1 ? "Delete " + std::to_string(ids.size()) + " clips" : "Delete", .icon = "trash-2", .shortcut = "Del", .danger = true};
    remove.action = [this, ids] { askDelete(ids, false); };
    if (ids.size() > 1)
      return {favorite, MenuItem::line(), remove};
    // The viewer shows how far the export is.
    const auto exportIt = [this, id] {
      open(id, false);
      startExport(id);
    };
    return {{.label = "Open", .icon = "play", .shortcut = "Enter", .action = [this, id] { open(id, true); }},
            {.label = "Edit", .icon = "scissors", .action = [this, id] { edit(id); }},
            {.label = "Export", .icon = "export", .disabled = exportBusy_, .action = exportIt},
            MenuItem::line(),
            favorite,
            {.label = "Rename", .icon = "pencil", .shortcut = "F2", .action = [this, id] { rename(id, NameEdit::Place::Card); }},
            {.label = "Copy file", .icon = "copy", .shortcut = "Ctrl+C", .action = [this, id] { copyFile(id); }},
            {.label = "Show in folder", .icon = "folder", .action = [this, id] { showInFolder(id); }},
            {.label = "Open in default player", .icon = "film", .action = [this, id] { openExternally(id); }},
            MenuItem::line(),
            remove};
  }

  void addShortcuts()
  {
    const ShortcutOptions held{.repeat = true};
    shortcut("Ctrl+F", [this] {
      if (auto* search = dynamic_cast<FieldElement*>(find("#search")); search && search->IsVisible(true))
        search->focusInput(true);
    });
    shortcut("Space", [this] {
      if (viewer_->isOpen())
        viewer_->toggle();
      else if (const std::string id = target(); !id.empty())
        open(id, true);
    });
    shortcut("Left", [this] { viewer_->seekBy(-kSeekStep); }, held);
    shortcut("Right", [this] { viewer_->seekBy(kSeekStep); }, held);
    shortcut("Shift+Left", [this] { viewer_->step(-1); }, held);
    shortcut("Shift+Right", [this] { viewer_->step(1); }, held);
    shortcut("Up", [this] { move(-1); }, held);
    shortcut("Down", [this] { move(1); }, held);
    shortcut("Del", [this] { askDelete(targets(), false); });
    shortcut("F2", [this] { rename(target(), layout_ == "full" ? NameEdit::Place::Title : NameEdit::Place::Card); });
    shortcut("Ctrl+C", [this] { copyFile(target()); });
    shortcut("Esc", [this] { escape(); });
  }

  // Ends whatever is going on, the innermost first.
  void escape()
  {
    if (cells_.name)
      closeName();
    else if (!confirming_.empty())
      cancelDelete();
    else if (player_->fullscreen())
      player_->setFullscreen(false);
    else if (viewer_->isOpen())
      closeViewer();
    else if (!selectedIds_.empty())
      clearSelection();
  }

  // --- every frame -------------------------------------------------------------

  bool frame()
  {
    if (!visible_ || !viewer_)
      return false;
    if (listStale_)
      rebuild();
    bool again = arrange();
    again |= viewer_->frame();
    again |= followName();
    // The buttons exist once the question has been laid out.
    if (focusConfirm_) {
      Rml::Element* cancel = confirmInViewer_ ? find("#viewer-delete-cancel") : find(".clip__confirm button");
      if (cancel && cancel->IsVisible(true)) {
        focusConfirm_ = false;
        cancel->Focus(Overlays::get().keyboardInUse());
      } else {
        again = true;
      }
    }
    return again;
  }

  // In this order: the cells read the list.
  ClipList list_;
  ClipCells cells_;
  std::unique_ptr<ClipViewer> viewer_;
  std::unique_ptr<editor::ClipExport> export_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  Rml::Element *page_ = nullptr, *body_ = nullptr, *clipList_ = nullptr, *pane_ = nullptr, *paneLayout_ = nullptr, *mediaBox_ = nullptr, *controls_ = nullptr;
  GridElement* grid_ = nullptr;
  PlayerElement* player_ = nullptr;
  Rml::DataModelHandle handle_;
  runtime::TimerId minute_ = 0;

  services::ClipQuery query_;
  ClipOrder order_ = ClipOrder::Newest;
  std::vector<std::string> selectedIds_;
  std::string wanted_;                // from the route, not in the library yet
  std::string confirming_, deleting_; // clip ids
  std::string importText_;
  float paneWidth_ = 0; // dp, 0: a share of the page
  float shownPane_ = kPaneLeast, pageWidth_ = 0;
  bool wantedPlays_ = true, confirmInViewer_ = false, focusConfirm_ = false;
  bool visible_ = true, listStale_ = false, expanded_ = false, preparing_ = false, selectName_ = false;

  ElementRef nameField_; // while a name is being typed
  Listeners nameListeners_;
  int names_ = 0, nameMissing_ = 0, saving_ = 0; // saving_: renames on their way
  std::vector<std::function<void()>> afterRename_;

  // What the RML shows.
  Rml::String tab_ = "all", search_, sort_ = "newest", view_ = "grid", layout_ = "closed";
  Rml::String selectedText_, summary_, empty_, emptyText_, emptyKeys_, positionText_, exportText_;
  std::array<int, 5> counts_{};
  std::vector<Rml::String> games_;
  int selected_ = 0, listed_ = 0;
  float exportPercent_ = 0;
  bool selectedFavorite_ = false, importing_ = false, hasPrevious_ = false, hasNext_ = false, exportBusy_ = false;
  Viewed v_;
};

} // namespace

void registerLibraryPage(Runtime& runtime)
{
  runtime.addStyle("rcss/library.rcss");
  runtime.router().add("library", [] { return std::make_unique<LibraryPage>(); }, {.keep = true});
}

} // namespace shard::ui::app
