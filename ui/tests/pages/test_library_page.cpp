// The library page in the real app shell with the sample library, without a
// window: everything goes through the mouse and the keyboard.
//
//   test_library_page [folder]   also writes pictures of what it opened
#include "page_test.h"

#include "app/pages/library/clip_list.h"
#include "services/fake_services.h"
#include "widgets/grid.h"
#include "widgets/player.h"

#include <RmlUi/Core/Elements/ElementFormControlInput.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

using namespace pagetest;
using contract::ClipRecord;

namespace {

services::LibraryService& library() { return app::services().library(); }

const ClipRecord* clipById(const std::string& id)
{
  for (const ClipRecord& clip : library().clips())
    if (clip.id == id)
      return &clip;
  return nullptr;
}
std::string fileOf(const std::string& id)
{
  const ClipRecord* clip = clipById(id);
  return clip ? clip->path.substr(clip->path.find_last_of("\\/") + 1) : "<gone>";
}

GridElement& grid(Runtime& ui) { return *GridElement::from(uitest::find(ui, "#clips")); }
size_t listed(Runtime& ui) { return grid(ui).geometry().size(); }

// The cell of an item on screen.
Rml::Element* cell(Runtime& ui, size_t index)
{
  Rml::ElementList cells;
  ui.document()->QuerySelectorAll(cells, "#clips .grid__cell");
  for (Rml::Element* element : cells)
    if (grid(ui).indexOf(element) == index)
      return element;
  return nullptr;
}
std::string title(Runtime& ui, size_t index) { return dom::textOf(cell(ui, index)->QuerySelector(".clip__title")); }
std::string part(Runtime& ui, size_t index, const char* selector) { return dom::trimmed(dom::textOf(cell(ui, index)->QuerySelector(selector))); }

void clickCell(Runtime& ui, size_t index, int modifiers = 0, int button = 0, const char* selector = ".clip__details")
{
  // Some buttons only appear under the mouse.
  uitest::moveTo(ui, uitest::centre(cell(ui, index)));
  ui.step(0.02);
  const Rml::Vector2f at = uitest::centre(cell(ui, index)->QuerySelector(selector));
  ui.context().ProcessMouseMove(static_cast<int>(at.x), static_cast<int>(at.y), modifiers);
  ui.step(0.02);
  ui.context().ProcessMouseButtonDown(button, modifiers);
  ui.context().ProcessMouseButtonUp(button, modifiers);
  settle(ui);
  ui.step(0.6); // two clicks on one place are not a double click
}
void doubleClickCell(Runtime& ui, size_t index)
{
  const Rml::Vector2f at = uitest::centre(cell(ui, index)->QuerySelector(".clip__details"));
  uitest::clickAt(ui, at);
  uitest::clickAt(ui, at);
  settle(ui);
}

bool viewing(Runtime& ui) { return visible(ui, "#viewer"); }
std::string viewed(Runtime& ui) { return shown(ui, ".viewer__filename"); }
bool playing(Runtime& ui) { return uitest::attribute(ui, "#viewer-player", "data-playing") == "true"; }
bool ready(Runtime& ui)
{
  return uitest::waitFor(ui, [&] { return uitest::attribute(ui, "#viewer-player", "data-shard-state") == "ready"; });
}
double position(Runtime& ui) // the first time of "0:11.4 / 0:30"
{
  const std::string text = shown(ui, "#viewer-player .player__time");
  const size_t colon = text.find(':');
  return std::atof(text.c_str()) * 60 + std::atof(text.c_str() + colon + 1);
}

// --- without a page ------------------------------------------------------------

void testNames()
{
  using app::hasAutomaticName;
  CHECK(hasAutomaticName("clip-20261217-124100-123456"));
  CHECK(hasAutomaticName("recording-20261217-124100-123456"));
  CHECK(hasAutomaticName("clip_2026-12-17_12-41-00"));
  CHECK(hasAutomaticName("clip-20261217-124100-123456-edited-2"));
  CHECK(hasAutomaticName("MedalTVPixelGolf220261217124100123"));
  CHECK(!hasAutomaticName("clip of the year"));
  CHECK(!hasAutomaticName("clip-2026"));
  CHECK(!hasAutomaticName("Recording 4"));
  CHECK(!hasAutomaticName("Triple on mid"));
}

void testList()
{
  app::ClipList list(app::services().system());
  const double now = app::nowMs(), hour = 3'600'000;
  std::vector<ClipRecord> clips(6);
  const double ages[] = {1, 20, 2 * 24, 6 * 24, 7 * 24, 30 * 24};
  for (size_t i = 0; i < clips.size(); ++i) {
    clips[i].id = std::to_string(i);
    clips[i].path = std::string("C:/x/") + "fbdcae"[i] + ".mp4";
    clips[i].createdAt = now - ages[i] * hour;
    clips[i].durationMs = 1000 * static_cast<double>(i);
    clips[i].game = i % 2 ? "Koi" : "Bastion Nine";
  }
  CHECK(list.build(clips, {}, app::ClipOrder::Newest, now));
  CHECK(!list.build(clips, {}, app::ClipOrder::Newest, now));
  // 17 December 2026 is a Thursday.
  std::vector<std::string> headings;
  for (const auto& section : list.sections())
    headings.push_back(section.heading);
  CHECK(headings == (std::vector<std::string>{"Today", "Yesterday", "Tuesday", "Friday", "10 Dec 2026", "17 Nov 2026"}));
  CHECK(list.build(clips, {}, app::ClipOrder::Name, now));
  CHECK_EQ(list[0].id, std::string("4"));
  CHECK_EQ(list.indexOf("0"), size_t(5));
  CHECK_EQ(list.indexOf("9"), size_t(6));
  CHECK_EQ(list.sections().size(), size_t(1));
  list.build(clips, {}, app::ClipOrder::Game, now);
  CHECK_EQ(list.sections().size(), size_t(2));
  CHECK_EQ(list.sections()[0].heading, std::string("Bastion Nine"));
  list.build(clips, {}, app::ClipOrder::Longest, now);
  CHECK_EQ(list[0].id, std::string("5"));
  // The orders that only a column of the list has.
  const auto ids = [&](app::ClipOrder order) {
    list.build(clips, {}, order, now);
    std::string out;
    for (size_t i = 0; i < list.size(); ++i)
      out += list[i].id;
    return out;
  };
  clips[1].source = clips[4].source = "recording";
  clips[2].source = "edited";
  CHECK_EQ(ids(app::ClipOrder::Shortest), std::string("012345"));
  CHECK_EQ(ids(app::ClipOrder::Name), std::string("413250"));
  CHECK_EQ(ids(app::ClipOrder::NameReversed), std::string("052314"));
  CHECK_EQ(ids(app::ClipOrder::Type), std::string("035214")); // clips, edits, recordings, each as in the library
  CHECK_EQ(list.sections().size(), size_t(3));
  CHECK_EQ(list.sections()[1].heading, std::string("Edits"));
  CHECK_EQ(ids(app::ClipOrder::TypeReversed), std::string("142035"));
  CHECK_EQ(ids(app::ClipOrder::GameReversed), std::string("135024"));
  for (int i = 0; i <= static_cast<int>(app::ClipOrder::TypeReversed); ++i)
    CHECK(app::orderFromId(app::orderId(static_cast<app::ClipOrder>(i))) == static_cast<app::ClipOrder>(i));
  // The day changes while the app is open.
  list.build(clips, {}, app::ClipOrder::Newest, now);
  CHECK(list.build(clips, {}, app::ClipOrder::Newest, now + 24 * hour));
  CHECK_EQ(list.sections()[0].heading, std::string("Yesterday"));
}

// --- the list ------------------------------------------------------------------

void testFilters(Runtime& ui)
{
  const size_t all = library().clips().size();
  CHECK_EQ(listed(ui), all);
  CHECK_EQ(shown(ui, "#tabs button[value=\"all\"] span"), std::to_string(all));
  CHECK(shown(ui, ".library-summary").find(std::to_string(all) + " clips, ") == 0);
  CHECK_EQ(shown(ui, "#clips .grid__heading"), std::string("Today9"));
  picture(ui, "grid");

  click(ui, "#tabs button[value=\"favorites\"]");
  const auto favorites = static_cast<size_t>(std::count_if(library().clips().begin(), library().clips().end(), [](const ClipRecord& c) { return c.protectedClip != 0; }));
  CHECK_EQ(listed(ui), favorites);
  CHECK_EQ(uitest::attribute(ui, "#tabs button[value=\"favorites\"]", "aria-pressed"), std::string("true"));
  CHECK_EQ(uitest::count(ui, "#clips .clip[data-favorite=\"false\"]"), 0);
  click(ui, "#tabs button[value=\"recording\"]");
  CHECK_EQ(uitest::count(ui, "#clips .clip"), uitest::count(ui, "#clips .clip[data-source=\"recording\"]"));
  click(ui, "#tabs button[value=\"all\"]");

  // By name, by the date on the card, and nothing.
  press(ui, KI_F, KM_CTRL);
  uitest::type(ui, "that one");
  settle(ui);
  CHECK(listed(ui) > 0 && listed(ui) < all);
  CHECK(title(ui, 0).find("that one") == 0);
  retype(ui, "16 Dec 2026");
  CHECK_EQ(shown(ui, "#clips .grid__heading"), std::string("Yesterday10"));
  retype(ui, "nothing has this name");
  CHECK_EQ(listed(ui), size_t(0));
  CHECK(shown(ui, ".library-empty").find("No clips match.") == 0);
  CHECK(!visible(ui, "#import"));
  picture(ui, "no-match");
  click(ui, "#clear-filters");
  CHECK_EQ(listed(ui), all);
  CHECK_EQ(uitest::attribute(ui, "#search", "value"), std::string());

  click(ui, "#game");
  CHECK(choose(ui, "Koi"));
  CHECK(listed(ui) > 0 && listed(ui) < all);
  CHECK_EQ(uitest::attribute(ui, "#game", "value"), std::string("Koi"));
  picture(ui, "game");
  click(ui, "#game");
  CHECK(choose(ui, "All games"));
  CHECK_EQ(listed(ui), all);
}

void testOrders(Runtime& ui)
{
  click(ui, "#sort");
  CHECK(choose(ui, "Longest"));
  CHECK_EQ(shown(ui, "#clips .grid__heading span"), std::string("Longest first"));
  const std::string longest = part(ui, 0, ".clip__duration");
  click(ui, "#sort");
  CHECK(choose(ui, "Game"));
  CHECK_EQ(shown(ui, "#clips .grid__heading span"), std::string("Bastion Nine"));
  picture(ui, "by-game");

  click(ui, "#view button[value=\"list\"]");
  CHECK_EQ(uitest::attribute(ui, "#clips", "mode"), std::string("list"));
  // Every column sorts, and a second click turns the order round. The menu has
  // no more entries for that, but says what the order is.
  struct Expected {
    const char *column, *first, *firstArrow, *firstText, *second, *secondText;
  };
  for (const Expected& e : {Expected{".library-column--name", "name", "ascending", "Name", "name-reversed", "Name, Z to A"},
                            {".clip__cell--type", "type", "ascending", "Type", "type-reversed", "Type, Z to A"},
                            {".clip__cell--game", "game", "ascending", "Game", "game-reversed", "Game, Z to A"},
                            {".clip__cell--length", "longest", "descending", "Longest", "shortest", "Shortest"},
                            {".clip__cell--size", "largest", "descending", "Largest", "smallest", "Smallest"}}) {
    const std::string column = std::string(".library-columns ") + e.column;
    const auto edge = [&] { return cell(ui, 0)->GetAttribute<Rml::String>("aria-label", ""); };
    click(ui, column);
    CHECK_EQ(uitest::attribute(ui, "#sort", "value"), std::string(e.first));
    CHECK_EQ(uitest::attribute(ui, column, "data-sorted"), std::string(e.firstArrow));
    CHECK_EQ(shown(ui, "#sort .shard-select__value"), std::string(e.firstText));
    const std::string top = edge();
    click(ui, column);
    CHECK_EQ(uitest::attribute(ui, "#sort", "value"), std::string(e.second));
    CHECK(uitest::attribute(ui, column, "data-sorted") != e.firstArrow);
    CHECK_EQ(shown(ui, "#sort .shard-select__value"), std::string(e.secondText));
    Rml::Element* text = uitest::find(ui, "#sort .shard-select__value");
    CHECK(text->GetScrollWidth() <= text->GetClientWidth() + 1);
    CHECK(edge() != top);
    CHECK_EQ(uitest::count(ui, ".library-columns [data-sorted=\"ascending\"], .library-columns [data-sorted=\"descending\"]"), 1);
  }
  click(ui, "#sort");
  CHECK_EQ(uitest::count(ui, ".menu__item"), 7);
  CHECK(menuItem(ui, "Smallest") == nullptr);
  press(ui, KI_ESCAPE);
  click(ui, ".library-column.clip__cell--length");
  CHECK_EQ(part(ui, 0, ".clip__cell--length"), longest);
  CHECK_EQ(uitest::attribute(ui, "#sort", "value"), std::string("longest"));
  click(ui, ".library-column.clip__cell--date");
  CHECK_EQ(part(ui, 0, ".clip__cell--date"), std::string("17 Dec 2026, 12:41"));
  click(ui, ".library-column.clip__cell--date");
  CHECK_EQ(uitest::attribute(ui, "#sort", "value"), std::string("oldest"));
  picture(ui, "list");
  click(ui, ".library-column.clip__cell--date");
  click(ui, "#view button[value=\"grid\"]");
  CHECK_EQ(title(ui, 0), std::string("Pixel Golf 2"));
}

void testSelection(Runtime& ui)
{
  clickCell(ui, 0);
  CHECK_EQ(grid(ui).selectedCount(), size_t(1));
  CHECK(!viewing(ui)); // one click only selects
  CHECK(visible(ui, "#search"));
  clickCell(ui, 2, KM_CTRL);
  clickCell(ui, 3, KM_CTRL);
  CHECK_EQ(grid(ui).selectedCount(), size_t(3));
  CHECK(!visible(ui, "#search"));
  CHECK(shown(ui, ".library-selected").find("3 selected, ") == 0);
  picture(ui, "selected");

  // The same clips stay selected when the library changes.
  const std::string first = library().clips()[0].id;
  click(ui, "#selection-favorite");
  CHECK(clipById(first)->protectedClip != 0);
  CHECK_EQ(grid(ui).selectedCount(), size_t(3));
  CHECK_EQ(shown(ui, "#selection-favorite"), std::string("Remove from favorites"));
  click(ui, "#tabs button[value=\"favorites\"]");
  CHECK_EQ(grid(ui).selectedCount(), size_t(3));
  CHECK(grid(ui).selection() == (std::vector<size_t>{0, 1, 2}));
  click(ui, "#tabs button[value=\"all\"]");
  CHECK(grid(ui).selection() == (std::vector<size_t>{0, 2, 3}));
  click(ui, "#selection-favorite");
  CHECK(clipById(first)->protectedClip == 0);

  click(ui, "#selection-clear");
  CHECK_EQ(grid(ui).selectedCount(), size_t(0));
  CHECK(visible(ui, "#search"));

  clickCell(ui, 1);
  clickCell(ui, 6, KM_SHIFT);
  CHECK_EQ(grid(ui).selectedCount(), size_t(6));
  // Deleting several asks once, and Enter does not delete.
  const size_t before = library().clips().size();
  press(ui, KI_DELETE);
  CHECK_EQ(shown(ui, ".modal__title"), std::string("Delete 6 clips?"));
  picture(ui, "delete-several");
  press(ui, KI_RETURN);
  CHECK_EQ(uitest::count(ui, ".modal"), 0);
  CHECK_EQ(library().clips().size(), before);
  press(ui, KI_DELETE);
  click(ui, ".modal button[variant=\"danger\"]");
  CHECK_EQ(library().clips().size(), before - 6);
  CHECK_EQ(listed(ui), before - 6);
  CHECK_EQ(grid(ui).selectedCount(), size_t(0));
  CHECK_EQ(library().clips()[0].id, first);
}

void testCardActions(Runtime& ui)
{
  const std::string id = library().clips()[0].id;
  clickCell(ui, 0, 0, 0, ".clip__star");
  CHECK(clipById(id)->protectedClip != 0);
  CHECK(!viewing(ui));
  clickCell(ui, 0, 0, 0, ".clip__star");
  CHECK(clipById(id)->protectedClip == 0);

  // Dragged out of the window: the system takes the release of the button, and
  // that is no click.
  const Rml::Vector2f at = uitest::centre(cell(ui, 0)->QuerySelector(".clip__thumb"));
  for (int i = 0; i < 2; ++i) {
    uitest::moveTo(ui, at);
    ui.context().ProcessMouseButtonDown(0, 0);
    uitest::moveTo(ui, at + Rml::Vector2f(20, 0));
    settle(ui);
    CHECK(!viewing(ui));
    CHECK_EQ(grid(ui).IsPseudoClassSet("active"), false);
    ui.step(0.6);
  }

  // The menu of the right mouse button and of the button in the card.
  clickCell(ui, 1, 0, 1);
  CHECK(grid(ui).isSelected(1));
  for (const char* label : {"Open", "Edit", "Export", "Favorite", "Rename", "Copy file", "Show in folder", "Open in default player", "Delete"})
    CHECK(menuItem(ui, label) != nullptr);
  picture(ui, "menu");
  press(ui, KI_ESCAPE);
  clickCell(ui, 0, 0, 0, ".clip__more");
  CHECK(grid(ui).isSelected(0) && !grid(ui).isSelected(1));
  CHECK(choose(ui, "Favorite"));
  CHECK(clipById(id)->protectedClip != 0);
  // By keyboard, at the clip with the cursor.
  clickCell(ui, 0);
  press(ui, KI_APPS);
  CHECK(choose(ui, "Remove from favorites"));
  CHECK(clipById(id)->protectedClip == 0);

  // Deleting asks in the card.
  const size_t before = library().clips().size();
  const std::string next = library().clips()[1].id;
  clickCell(ui, 0);
  press(ui, KI_DELETE);
  CHECK(cell(ui, 0)->QuerySelector(".clip__confirm") != nullptr);
  CHECK_EQ(uitest::count(ui, ".modal"), 0);
  picture(ui, "delete-card");
  press(ui, KI_ESCAPE);
  CHECK_EQ(uitest::count(ui, ".clip__confirm"), 0);
  CHECK_EQ(uitest::focused(ui), std::string("shard-grid#clips"));
  press(ui, KI_DELETE);
  press(ui, KI_RETURN); // Cancel has the focus
  CHECK_EQ(library().clips().size(), before);
  CHECK_EQ(uitest::count(ui, ".clip__confirm"), 0);
  press(ui, KI_DELETE);
  click(ui, ".clip__confirm button[variant=\"danger\"]");
  CHECK_EQ(library().clips().size(), before - 1);
  CHECK_EQ(library().clips()[0].id, next);
  CHECK_EQ(title(ui, 0), app::ClipList(app::services().system()).title(library().clips()[0]));
  CHECK(grid(ui).isSelected(0)); // the keyboard goes on from here
}

// The field a name became, "" when there is none.
std::string typedName(Runtime& ui)
{
  auto* field = dynamic_cast<Rml::ElementFormControlInput*>(uitest::find(ui, ".rename__input"));
  return field && field->IsVisible(true) ? field->GetValue() : "";
}
std::string selectedText(Runtime& ui)
{
  Rml::String text;
  if (auto* field = dynamic_cast<Rml::ElementFormControlInput*>(uitest::find(ui, ".rename__input")))
    field->GetSelection(nullptr, nullptr, &text);
  return text;
}
void doubleClick(Runtime& ui, Rml::Element* element)
{
  const Rml::Vector2f at = uitest::centre(element);
  uitest::clickAt(ui, at);
  uitest::clickAt(ui, at);
  settle(ui);
}

void testRename(Runtime& ui)
{
  const std::string id = library().clips()[0].id;
  const std::string before = fileOf(id), name = before.substr(0, before.size() - 4);

  // A double click on the name makes it a field, with all of it selected. One
  // on the rest of the card still opens the clip.
  doubleClick(ui, cell(ui, 0)->QuerySelector(".clip__title"));
  CHECK_EQ(uitest::count(ui, ".modal"), 0);
  CHECK(!viewing(ui));
  CHECK_EQ(uitest::focused(ui), std::string("input"));
  CHECK_EQ(typedName(ui), name);
  CHECK_EQ(selectedText(ui), name);
  picture(ui, "rename");
  press(ui, KI_ESCAPE);
  CHECK_EQ(typedName(ui), std::string());
  CHECK_EQ(uitest::focused(ui), std::string("shard-grid#clips"));
  CHECK_EQ(fileOf(id), before);

  // A name that does not work stays until it does.
  press(ui, KI_F2);
  CHECK_EQ(selectedText(ui), name);
  uitest::type(ui, "what?");
  settle(ui);
  CHECK(!part(ui, 0, ".clip__error").empty());
  picture(ui, "rename-wrong");
  press(ui, KI_RETURN);
  CHECK_EQ(typedName(ui), std::string("what?"));
  CHECK_EQ(fileOf(id), before);
  retype(ui, "Triple on mid");
  CHECK(part(ui, 0, ".clip__error").empty());
  // New clips arrive while someone types: the cards are made anew.
  grid(ui).refresh();
  settle(ui);
  CHECK_EQ(typedName(ui), std::string("Triple on mid"));
  CHECK_EQ(uitest::focused(ui), std::string("input"));
  CHECK_EQ(selectedText(ui), std::string());
  press(ui, KI_RETURN);
  CHECK_EQ(typedName(ui), std::string());
  CHECK_EQ(fileOf(id), std::string("Triple on mid.mp4"));
  CHECK_EQ(title(ui, 0), std::string("Triple on mid"));
  CHECK_EQ(uitest::focused(ui), std::string("shard-grid#clips"));

  // From the menu. A click elsewhere takes the name, too.
  clickCell(ui, 0, 0, 1);
  uitest::clickAt(ui, uitest::centre(menuItem(ui, "Rename")));
  settle(ui);
  CHECK_EQ(selectedText(ui), std::string("Triple on mid"));
  uitest::type(ui, "Quad");
  clickCell(ui, 1);
  CHECK_EQ(typedName(ui), std::string());
  CHECK_EQ(fileOf(id), std::string("Quad.mp4"));
  CHECK(grid(ui).isSelected(1));

  // Nothing changes without a name, and a wrong one is not lost silently.
  clickCell(ui, 0);
  press(ui, KI_F2);
  retype(ui, "");
  clickCell(ui, 1);
  CHECK_EQ(fileOf(id), std::string("Quad.mp4"));
  clickCell(ui, 0);
  press(ui, KI_F2);
  retype(ui, "a/b");
  clickCell(ui, 1);
  CHECK_EQ(typedName(ui), std::string());
  CHECK_EQ(fileOf(id), std::string("Quad.mp4"));
  CHECK(!part(ui, 0, ".clip__error").empty());

  // Scrolled out of sight it is done as well.
  clickCell(ui, 0);
  press(ui, KI_F2);
  retype(ui, "Triple on mid");
  grid(ui).SetScrollTop(100000);
  settle(ui);
  ui.step(0.3);
  settle(ui);
  grid(ui).SetScrollTop(0);
  settle(ui);
  CHECK_EQ(fileOf(id), std::string("Triple on mid.mp4"));
  CHECK_EQ(title(ui, 0), std::string("Triple on mid"));

  // The same in the list.
  click(ui, "#view button[value=\"list\"]");
  doubleClick(ui, cell(ui, 0)->QuerySelector(".clip__title"));
  CHECK_EQ(selectedText(ui), std::string("Triple on mid"));
  picture(ui, "rename-row");
  press(ui, KI_ESCAPE);
  click(ui, "#view button[value=\"grid\"]");
}

// --- the viewer ----------------------------------------------------------------

void testViewer(Runtime& ui)
{
  doubleClickCell(ui, 1);
  CHECK(viewing(ui) && visible(ui, "#clips"));
  CHECK_EQ(uitest::attribute(ui, "#library", "data-viewer"), std::string("docked"));
  CHECK_EQ(viewed(ui), fileOf(library().clips()[1].id));
  CHECK(ready(ui));
  CHECK(playing(ui));
  ui.step(0.5);
  CHECK(position(ui) > 0.3);
  picture(ui, "viewer");

  // The arrows go through the clips; playing goes on.
  press(ui, KI_RIGHT);
  CHECK_EQ(viewed(ui), fileOf(library().clips()[2].id));
  CHECK(grid(ui).isSelected(2) && grid(ui).selectedCount() == 1);
  CHECK(ready(ui) && playing(ui));
  press(ui, KI_SPACE);
  CHECK(!playing(ui));
  const double stopped = position(ui);
  ui.step(0.5);
  CHECK_EQ(position(ui), stopped);
  clickCell(ui, 0);
  CHECK_EQ(viewed(ui), std::string("Triple on mid.mp4"));
  CHECK(ready(ui) && !playing(ui));

  // With the focus on the video they seek instead.
  click(ui, "#viewer-player .player__stage");
  CHECK(playing(ui));
  press(ui, KI_SPACE);
  const double from = position(ui);
  press(ui, KI_RIGHT);
  CHECK(std::abs(position(ui) - from - 5) < 0.11);
  press(ui, KI_LEFT);
  CHECK(std::abs(position(ui) - from) < 0.11);
  press(ui, KI_DOWN);
  CHECK_EQ(viewed(ui), fileOf(library().clips()[1].id));
  press(ui, KI_UP);
  CHECK_EQ(viewed(ui), std::string("Triple on mid.mp4"));

  // The pane can be dragged and remembers it; a double click resets it.
  const float before = dom::rectOf(uitest::find(ui, "#viewer")).width;
  const Rml::Vector2f split = uitest::centre(uitest::find(ui, "#viewer-split"));
  uitest::moveTo(ui, split);
  ui.context().ProcessMouseButtonDown(0, 0);
  uitest::moveTo(ui, split - Rml::Vector2f(60, 0));
  ui.step(0.02);
  uitest::moveTo(ui, split - Rml::Vector2f(100, 0));
  settle(ui);
  ui.context().ProcessMouseButtonUp(0, 0);
  settle(ui);
  CHECK(std::abs(dom::rectOf(uitest::find(ui, "#viewer")).width - before - 100) < 6);
  CHECK(app::recall("library.viewer-width", 0.f) > before);
  uitest::clickAt(ui, uitest::centre(uitest::find(ui, "#viewer-split")));
  uitest::clickAt(ui, uitest::centre(uitest::find(ui, "#viewer-split")));
  settle(ui);
  CHECK(std::abs(dom::rectOf(uitest::find(ui, "#viewer")).width - before) < 1);

  // Esc clears the search first and closes the viewer then.
  click(ui, "#search");
  uitest::type(ui, "triple");
  settle(ui);
  press(ui, KI_ESCAPE);
  CHECK_EQ(uitest::find(ui, "#search")->GetAttribute<Rml::String>("value", "-"), std::string());
  CHECK(viewing(ui));
  press(ui, KI_ESCAPE);
  CHECK(!viewing(ui));
  clickCell(ui, 0, 0, 0, ".clip__thumb");
  CHECK(ready(ui));

  // Over the whole page and back.
  click(ui, "#viewer-expand");
  CHECK(!visible(ui, "#clips") && visible(ui, "#back"));
  CHECK(shown(ui, ".library-position").find("1 of ") == 0);
  CHECK(disabled(ui, "#previous") && !disabled(ui, "#next"));
  click(ui, "#next");
  CHECK_EQ(viewed(ui), fileOf(library().clips()[1].id));
  picture(ui, "viewer-full");
  click(ui, "#viewer-expand");
  CHECK(visible(ui, "#clips") && !visible(ui, "#back"));

  // Full screen ends with Escape, and only then the viewer closes.
  auto* player = PlayerElement::from(uitest::find(ui, "#viewer-player"));
  player->setFullscreen(true);
  settle(ui);
  CHECK(dom::rectOf(player).width > 1590);
  press(ui, KI_ESCAPE);
  CHECK(!player->fullscreen() && viewing(ui));
  press(ui, KI_ESCAPE);
  CHECK(!viewing(ui));
  CHECK_EQ(uitest::focused(ui), std::string("shard-grid#clips"));
  press(ui, KI_RETURN);
  CHECK(viewing(ui));
  click(ui, "#viewer-close");
  CHECK(!viewing(ui));
}

void testViewerActions(Runtime& ui)
{
  clickCell(ui, 1);
  press(ui, KI_SPACE);
  CHECK(ready(ui));
  const std::string id = library().clips()[1].id, next = library().clips()[2].id;
  click(ui, "#viewer-favorite");
  CHECK(clipById(id)->protectedClip != 0);
  CHECK_EQ(uitest::attribute(ui, "#viewer-favorite", "aria-pressed"), std::string("true"));
  click(ui, "#viewer-favorite");

  // Renaming goes on where the video was.
  press(ui, KI_SPACE);
  const double before = position(ui);
  click(ui, "#viewer-rename");
  CHECK_EQ(uitest::count(ui, ".modal"), 0);
  CHECK_EQ(selectedText(ui) + ".mp4", fileOf(id));
  picture(ui, "viewer-rename");
  retype(ui, "a:b");
  CHECK(!shown(ui, ".rename__error").empty());
  retype(ui, "Renamed here");
  press(ui, KI_RETURN);
  CHECK_EQ(typedName(ui), std::string());
  CHECK_EQ(viewed(ui), std::string("Renamed here.mp4"));
  CHECK_EQ(shown(ui, ".viewer__title"), std::string("Renamed here"));
  CHECK(ready(ui) && std::abs(position(ui) - before) < 0.11 && !playing(ui));
  doubleClick(ui, uitest::find(ui, ".viewer__title"));
  CHECK_EQ(selectedText(ui), std::string("Renamed here"));
  picture(ui, "viewer-rename-title");
  press(ui, KI_ESCAPE);
  CHECK(viewing(ui) && typedName(ui).empty());
  // What needs the file waits for its new name.
  doubleClick(ui, uitest::find(ui, ".viewer__title"));
  retype(ui, "And back");
  click(ui, "#viewer-copy");
  settle(ui);
  CHECK_EQ(viewed(ui), std::string("And back.mp4"));

  // Deleting asks in the viewer and goes on with the clip after it.
  click(ui, "#viewer-delete");
  CHECK(visible(ui, "#viewer-delete-confirm") && !visible(ui, "#viewer-edit"));
  CHECK_EQ(uitest::count(ui, ".clip__confirm"), 0);
  picture(ui, "viewer-delete");
  press(ui, KI_ESCAPE);
  CHECK(visible(ui, "#viewer-edit") && clipById(id));
  click(ui, "#viewer-delete");
  click(ui, "#viewer-delete-confirm");
  CHECK(!clipById(id));
  CHECK(viewing(ui));
  CHECK_EQ(viewed(ui), fileOf(next));
  CHECK(grid(ui).isSelected(1));

  click(ui, "#viewer-copy");
  CHECK(visible(ui, ".toast"));

  // The whole clip is exported, with its progress in the viewer.
  click(ui, "#viewer-export");
  CHECK(visible(ui, "#viewer-export-cancel") && !visible(ui, "#viewer-export"));
  CHECK(shown(ui, ".viewer__export-text").find("Preparing export") == 0);
  picture(ui, "viewer-export");
  bool quit = false;
  CHECK(!ui.router().mayQuit([&] { quit = true; }));
  settle(ui);
  press(ui, KI_ESCAPE);
  CHECK(!quit && uitest::count(ui, ".modal") == 0);
  click(ui, "#viewer-export-cancel");
  CHECK(uitest::waitFor(ui, [&] { return visible(ui, "#viewer-export"); }));
  const size_t clips = library().clips().size();
  click(ui, "#viewer-export");
  CHECK(uitest::waitFor(ui, [&] { return uitest::find(ui, "#export-open") != nullptr; }));
  settle(ui);
  CHECK_EQ(library().clips().size(), clips + 1);
  press(ui, KI_RETURN); // "Show in library"
  CHECK(uitest::waitFor(ui, [&] { return viewed(ui) == fileOf(library().clips()[0].id); }));
  CHECK_EQ(library().clips()[0].source, std::string("edited"));
}

void testRoutes(Runtime& ui)
{
  // Another page and back: the clip is still there, and stands still.
  const std::string open = library().clips()[3].id;
  ui.router().go("library", {{"clip", open}});
  settle(ui);
  CHECK_EQ(viewed(ui), fileOf(open));
  CHECK(ready(ui) && playing(ui));
  ui.step(1);
  ui.router().go("capture");
  settle(ui);
  ui.router().go("library");
  settle(ui);
  CHECK_EQ(viewed(ui), fileOf(open));
  CHECK(!playing(ui));
  CHECK(ready(ui) && position(ui) > 0.9);

  // Filters that would hide a linked clip go.
  click(ui, "#tabs button[value=\"recording\"]");
  ui.router().go("library", {{"clip", library().clips()[1].id}, {"play", "0"}});
  settle(ui);
  CHECK_EQ(viewed(ui), fileOf(library().clips()[1].id));
  CHECK_EQ(uitest::attribute(ui, "#tabs", "value"), std::string("all"));
  CHECK(ready(ui) && !playing(ui));

  // A link to a clip that is still on its way into the library.
  const std::string later = "export-" + std::to_string(library().clips().size());
  ui.router().go("library", {{"clip", later}});
  settle(ui);
  CHECK_EQ(viewed(ui), fileOf(library().clips()[1].id));
  library().addExport("D:\\Clips\\editor\\Late.mp4", std::string("Koi"));
  settle(ui);
  CHECK_EQ(viewed(ui), std::string("Late.mp4"));

  // "Edit" goes to the editor with this clip.
  click(ui, "#viewer-edit");
  CHECK_EQ(ui.router().current(), std::string("editor"));
  CHECK(uitest::waitFor(ui, [&] { return shown(ui, ".editor-name__text") == "Late"; }));
  ui.router().back();
  settle(ui);
  CHECK_EQ(viewed(ui), std::string("Late.mp4"));
}

// New clips arrive while the user is further down.
void testScrolling(Runtime& ui)
{
  press(ui, KI_ESCAPE);
  press(ui, KI_ESCAPE);
  grid(ui).SetScrollTop(3000);
  settle(ui);
  Rml::ElementList cells;
  ui.document()->QuerySelectorAll(cells, "#clips .grid__cell");
  const float top = dom::rectOf(&grid(ui)).y;
  const auto onScreen = [&] {
    Rml::ElementList now;
    ui.document()->QuerySelectorAll(now, "#clips .grid__cell");
    for (Rml::Element* e : now)
      if (dom::rectOf(e).y > top + 40)
        return std::pair(dom::textOf(e->QuerySelector(".clip__file")), dom::rectOf(e).y);
    return std::pair(std::string(), 0.f);
  };
  const auto before = onScreen();
  static_cast<services::FakeServices&>(app::services()).simulateClip(30);
  ui.step(3);
  settle(ui);
  Rml::ElementList now;
  ui.document()->QuerySelectorAll(now, "#clips .grid__cell");
  bool found = false;
  for (Rml::Element* e : now)
    found = found || (dom::textOf(e->QuerySelector(".clip__file")) == before.first && std::abs(dom::rectOf(e).y - before.second) < 260);
  CHECK(found);
}

void testWide()
{
  App app("replay", 1600, 1000, "library");
  testList();
  testFilters(app.ui());
  testOrders(app.ui());
  testSelection(app.ui());
  testCardActions(app.ui());
  testRename(app.ui());
  testViewer(app.ui());
  testViewerActions(app.ui());
  testRoutes(app.ui());
  testScrolling(app.ui());
  // What the next start finds.
  click(app.ui(), "#tabs button[value=\"clip\"]");
}

// Half a screen: the viewer takes the place of the clips.
void testNarrow()
{
  App app("idle", 800, 1000, "library");
  Runtime& ui = app.ui();
  CHECK_EQ(uitest::attribute(ui, "#tabs", "value"), std::string("clip")); // from the last start
  click(ui, "#tabs button[value=\"all\"]");
  clickCell(ui, 2);
  press(ui, KI_SPACE);
  CHECK(viewing(ui) && !visible(ui, "#clips"));
  CHECK(!visible(ui, "#viewer-expand") && visible(ui, "#back"));
  CHECK(ready(ui));
  picture(ui, "narrow");
  press(ui, KI_DOWN);
  CHECK_EQ(viewed(ui), fileOf(library().clips()[3].id));
  press(ui, KI_DELETE);
  CHECK(visible(ui, "#viewer-delete-confirm"));
  press(ui, KI_ESCAPE);
  click(ui, "#back");
  CHECK(!viewing(ui) && visible(ui, "#clips"));
  CHECK(grid(ui).isSelected(3));
  // "Library" in the sidebar is another way back.
  press(ui, KI_RETURN);
  CHECK(viewing(ui));
  click(ui, "[data-shard-nav=\"library\"]");
  CHECK(!viewing(ui));
}

void testEmpty()
{
  {
    App app("starting", 1100, 760, "library");
    CHECK(shown(app.ui(), ".library-empty").find("Loading clips") == 0);
    CHECK(!visible(app.ui(), "#import"));
  }
  App app("empty", 1100, 760, "library");
  Runtime& ui = app.ui();
  CHECK(shown(ui, ".library-empty").find("No clips yet.") == 0);
  CHECK(visible(ui, ".library-empty shard-keys"));
  press(ui, KI_SPACE);
  press(ui, KI_DELETE);
  press(ui, KI_F2);
  press(ui, KI_RETURN);
  CHECK(!viewing(ui) && uitest::count(ui, ".modal") == 0);
  click(ui, "#import");
  CHECK(uitest::waitFor(ui, [&] { return listed(ui) == 6; }));
  settle(ui);
  CHECK(visible(ui, ".toast"));
  clickCell(ui, 0);
  press(ui, KI_A, KM_CTRL);
  press(ui, KI_DELETE);
  click(ui, ".modal button[variant=\"danger\"]");
  CHECK_EQ(listed(ui), size_t(0));
  CHECK(visible(ui, "#import"));
}

// After a move to a monitor with another scale the tabs are as wide as in a
// window that started there. They used to keep the old size of their text.
void testOtherScale()
{
  auto widths = [](Runtime& ui) {
    std::vector<float> out;
    Rml::ElementList tabs;
    ui.document()->QuerySelectorAll(tabs, "#tabs button");
    for (Rml::Element* tab : tabs)
      out.push_back(tab->GetBox().GetSize(Rml::BoxArea::Border).x);
    return out;
  };
  std::vector<float> there;
  {
    App app("idle", 2560, 1440, "library", 1.25f);
    there = widths(app.ui());
  }
  App app("idle", 1600, 900, "library");
  app.ui().resize(2560, 1440, 1.25f);
  settle(app.ui());
  const std::vector<float> moved = widths(app.ui());
  CHECK(!there.empty());
  CHECK_EQ(moved.size(), there.size());
  for (size_t i = 0; i < moved.size() && i < there.size(); ++i)
    CHECK(std::abs(moved[i] - there[i]) < 0.5f);
}

void run()
{
  testNames();
  testWide();
  testNarrow();
  testEmpty();
  testOtherScale();
}

} // namespace

int main(int argc, char** argv) { return finish(argc, argv, run); }
