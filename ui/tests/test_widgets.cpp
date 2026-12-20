// The shared controls, driven through the gallery page like a user would.
#include "ui_test_util.h"
#include "widget_tests.h"

#include "runtime/scroll_bars.h"
#include "runtime/shortcuts.h"
#include "widgets/overlays.h"
#include "widgets/grid.h"
#include "widgets/place.h"
#include "widgets/suggest.h"
#include "widgets/tooltip.h"
#include "widgets/widgets.h"

#include <chrono>

using namespace shard::ui;
using namespace uitest;
using Rml::Input::KeyIdentifier;
namespace In = Rml::Input;

namespace {

void testPlacement()
{
  const dom::Rect anchor{100, 100, 80, 32};
  Placed p = place(anchor, 200, 150, 1000, 700, Side::Below, Align::Start, 4, 8);
  CHECK(p.side == Side::Below);
  CHECK_EQ(p.x, 100.f);
  CHECK_EQ(p.y, 136.f);
  // No room below: above instead.
  p = place({100, 600, 80, 32}, 200, 150, 1000, 700, Side::Below, Align::Start, 4, 8);
  CHECK(p.side == Side::Above);
  CHECK_EQ(p.y, 446.f);
  // Never past the window edges.
  p = place({950, 100, 40, 32}, 200, 150, 1000, 700, Side::Below, Align::Start, 4, 8);
  CHECK_EQ(p.x, 792.f);
  p = place(anchor, 200, 150, 1000, 700, Side::Below, Align::End, 4, 8);
  CHECK_EQ(p.x, 8.f);
  // Too tall for both sides: the larger one, scrolling.
  p = place({100, 300, 80, 32}, 200, 1000, 1000, 700, Side::Below, Align::Start, 4, 8);
  CHECK(p.side == Side::Below);
  CHECK_EQ(p.maxHeight, 356.f);
  // Beside the anchor, flipped to the left at the right edge.
  p = place({900, 100, 80, 32}, 200, 150, 1000, 700, Side::Right, Align::Start, 4, 8);
  CHECK(p.side == Side::Left);
  CHECK_EQ(p.x, 696.f);
}

void testChords()
{
  CHECK(parseChord("Ctrl+Shift+S") == (KeyChord{In::KI_S, In::KM_CTRL | In::KM_SHIFT}));
  CHECK(parseChord("CommandOrControl+F8") == (KeyChord{In::KI_F8, In::KM_CTRL}));
  CHECK(parseChord("Ctrl++").key != In::KI_UNKNOWN);
  CHECK(parseChord("Hyper+Q").key == In::KI_UNKNOWN);
  const std::vector<std::string> parts = chordParts("ctrl+shift+f8");
  CHECK_EQ(parts.size(), size_t{3});
  if (parts.size() == 3) {
    CHECK_EQ(parts[0], "Ctrl");
    CHECK_EQ(parts[2], "F8");
  }
  CHECK_EQ(chordParts("CmdOrCtrl+del").back(), "Del");
}

void testButtons(Runtime& ui)
{
  CHECK(find(ui, "#add")->IsClassSet("btn--primary"));
  CHECK_EQ(attribute(ui, "#add", "data-variant"), "primary");
  CHECK(find(ui, "button[variant=icon]")->IsClassSet("icon-btn"));
  // Icon buttons are named by their tooltip.
  CHECK_EQ(attribute(ui, "#more", "title"), "More");
  // Also after the button was given to another item of a list. A title of its
  // own stays.
  Rml::Element* more = find(ui, "#more");
  more->SetAttribute("aria-label", "Edit another game");
  ui.step(0.02);
  CHECK_EQ(attribute(ui, "#more", "title"), "Edit another game");
  more->SetAttribute("title", "Own title");
  more->SetAttribute("aria-label", "More");
  ui.step(0.02);
  CHECK_EQ(attribute(ui, "#more", "title"), "Own title");
  more->SetAttribute("title", "More");

  // A loading button keeps its width and takes no clicks.
  Rml::Element* load = find(ui, "#load");
  const float width = load->GetBox().GetSize().x;
  click(ui, "#load");
  CHECK_EQ(attribute(ui, "#load", "data-loading"), "true");
  CHECK_EQ(count(ui, "#load .spinner"), 1);
  CHECK_EQ(load->GetBox().GetSize().x, width);
  int clicks = 0;
  auto counter = ui.document()->GetElementById("load");
  struct Count final : Rml::EventListener {
    int* n;
    explicit Count(int* n) : n(n) {}
    void ProcessEvent(Rml::Event&) override { ++*n; }
  } listener(&clicks);
  counter->AddEventListener(Rml::EventId::Click, &listener);
  click(ui, "#load");
  CHECK_EQ(clicks, 0);
  ui.step(1.6);
  ui.step(0.02);
  CHECK(!find(ui, "#load")->HasAttribute("data-loading") || attribute(ui, "#load", "data-loading") != "true");
  click(ui, "#load");
  CHECK_EQ(clicks, 1);
  counter->RemoveEventListener(Rml::EventId::Click, &listener);
  ui.step(1.6);

  // Disabled buttons take no clicks either.
  Rml::Element* disabled = find(ui, "button[variant=primary][disabled]");
  disabled->AddEventListener(Rml::EventId::Click, &listener);
  clickAt(ui, centre(disabled));
  CHECK_EQ(clicks, 1);
  disabled->RemoveEventListener(Rml::EventId::Click, &listener);
}

void testChoosing(Runtime& ui)
{
  // The segmented control and the duration field share one variable.
  CHECK_EQ(attribute(ui, "#length button[value=\"60\"]", "aria-pressed"), "true");
  click(ui, "#length button[value=\"120\"]");
  CHECK_EQ(attribute(ui, "#length button[value=\"120\"]", "aria-pressed"), "true");
  CHECK_EQ(attribute(ui, "#length button[value=\"60\"]", "aria-pressed"), "false");
  CHECK_EQ(attribute(ui, "#duration input", "value"), "2m");
  // Arrow keys move the choice.
  key(ui, In::KI_RIGHT);
  CHECK_EQ(attribute(ui, "#length", "value"), "300");
  CHECK_EQ(attribute(ui, "#duration input", "value"), "5m");

  // The switch flips and tells the model.
  CHECK_EQ(attribute(ui, "#switch", "aria-checked"), "true");
  click(ui, "#switch");
  CHECK_EQ(attribute(ui, "#switch", "aria-checked"), "false");
  CHECK_EQ(attribute(ui, "#switch .toggle", "data-checked"), "false");
  key(ui, In::KI_SPACE);
  CHECK_EQ(attribute(ui, "#switch", "aria-checked"), "true");

  // The slider and the number field share one variable too.
  find(ui, "#volume")->Focus(true);
  key(ui, In::KI_RIGHT);
  CHECK_EQ(attribute(ui, "#volume-number input", "value"), "41");
  key(ui, In::KI_END);
  CHECK_EQ(attribute(ui, "#volume-number input", "value"), "100");

  // Choice cards.
  click(ui, "shard-choices button[value=\"game\"]");
  CHECK_EQ(attribute(ui, "shard-choices button[value=\"game\"]", "aria-checked"), "true");
  CHECK_EQ(attribute(ui, "shard-choices button[value=\"auto\"]", "aria-checked"), "false");
}

void testSelect(Runtime& ui)
{
  CHECK_EQ(text(ui, "#select .shard-select__value"), "Newest");
  click(ui, "#select");
  CHECK_EQ(attribute(ui, "#select", "aria-expanded"), "true");
  CHECK_EQ(count(ui, ".overlays .menu"), 1);
  // The chosen row is marked and active.
  CHECK_EQ(attribute(ui, ".menu__item[aria-selected=\"true\"] .menu__label", "class"), "menu__label");
  CHECK_EQ(text(ui, ".menu__item[data-active] .menu__label"), "Newest");
  // Type to find; the disabled row is skipped.
  key(ui, In::KI_O);
  CHECK_EQ(text(ui, ".menu__item[data-active] .menu__label"), "Oldest");
  key(ui, In::KI_DOWN);
  key(ui, In::KI_DOWN);
  CHECK_EQ(text(ui, ".menu__item[data-active] .menu__label"), "A name that is much too long for this control");
  key(ui, In::KI_UP);
  CHECK_EQ(text(ui, ".menu__item[data-active] .menu__label"), "Largest");
  key(ui, In::KI_RETURN);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".overlays .menu"), 0);
  CHECK_EQ(attribute(ui, "#select", "value"), "large");
  CHECK_EQ(text(ui, "#select .shard-select__value"), "Largest");
  // The select in the bar is bound to the same variable.
  CHECK_EQ(text(ui, "shard-bar shard-select .shard-select__value"), "Largest");
  CHECK_EQ(focused(ui), "shard-select#select");

  // Escape closes without a change; a click elsewhere too.
  key(ui, In::KI_DOWN, In::KM_ALT);
  CHECK_EQ(count(ui, ".overlays .menu"), 1);
  key(ui, In::KI_ESCAPE);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".overlays .menu"), 0);
  click(ui, "#select");
  clickAt(ui, {5, 700});
  ui.step(0.02);
  CHECK_EQ(count(ui, ".overlays .menu"), 0);
  CHECK_EQ(attribute(ui, "#select", "value"), "large");

  // Many options scroll instead of filling the window. The chosen one and the
  // one the keyboard is at are in view.
  Rml::Element* select = find(ui, "#select");
  std::vector<Rml::Element*> added;
  for (int i = 0; i < 40; ++i) {
    Rml::Element* option = dom::add(select, "option");
    option->SetAttribute("value", "game-" + std::to_string(i));
    dom::setText(option, "Game " + std::to_string(i));
    added.push_back(option);
  }
  setValue(select, "game-30");
  ui.step(0.02);
  click(ui, "#select");
  ui.step(0.02);
  const auto inView = [&](const std::string& row) {
    const dom::Rect menu = dom::rectOf(find(ui, ".overlays .menu")), item = dom::rectOf(find(ui, row));
    return item.y >= menu.y && item.bottom() <= menu.bottom();
  };
  const float height = dom::rectOf(find(ui, ".overlays .menu")).height / ui.scale();
  CHECK(height > 300 && height <= 340);
  CHECK_EQ(text(ui, ".menu__item[aria-selected=\"true\"] .menu__label"), "Game 30");
  CHECK(inView(".menu__item[aria-selected=\"true\"]"));
  key(ui, In::KI_END);
  ui.step(0.02);
  CHECK_EQ(text(ui, ".menu__item[data-active] .menu__label"), "Game 39");
  CHECK(inView(".menu__item[data-active]"));
  key(ui, In::KI_ESCAPE);
  for (Rml::Element* option : added)
    select->RemoveChild(option);
  setValue(select, "large");
  ui.step(0.02);
}

void testFields(Runtime& ui)
{
  click(ui, "#memory input");
  key(ui, In::KI_A, In::KM_CTRL);
  type(ui, "abc");
  key(ui, In::KI_RETURN);
  CHECK_EQ(attribute(ui, "#memory", "data-shard-state"), "invalid");
  CHECK(text(ui, "#memory .field__error") != "");
  key(ui, In::KI_A, In::KM_CTRL);
  type(ui, "4096");
  key(ui, In::KI_RETURN);
  CHECK_EQ(attribute(ui, "#memory", "data-shard-state"), "");
  CHECK_EQ(attribute(ui, "#memory", "value"), "4096");
  // Arrow keys step, within the range.
  key(ui, In::KI_UP);
  CHECK_EQ(attribute(ui, "#memory input", "value"), "4224");

  click(ui, "#duration input");
  key(ui, In::KI_A, In::KM_CTRL);
  type(ui, "1h 2m");
  key(ui, In::KI_RETURN);
  CHECK_EQ(attribute(ui, "#duration", "data-shard-state"), "invalid"); // more than the maximum
  CHECK_EQ(attribute(ui, "#duration", "value"), "300");
  key(ui, In::KI_A, In::KM_CTRL);
  type(ui, "90s");
  key(ui, In::KI_RETURN);
  CHECK_EQ(attribute(ui, "#duration", "value"), "90");
  CHECK_EQ(attribute(ui, "#duration input", "value"), "1m 30s");
  CHECK_EQ(attribute(ui, "#length", "value"), "90"); // no preset is pressed now
  CHECK_EQ(count(ui, "#length button[aria-pressed=\"true\"]"), 0);
}

void testMenus(Runtime& ui)
{
  int chosen = 0;
  std::vector<MenuItem> items = {
      {.label = "Open"},
      {.label = "Rename", .shortcut = "F2", .action = [&] { chosen = 2; }},
      {.label = "Show in folder", .disabled = true},
      MenuItem::line(),
      {.label = "Delete", .danger = true, .action = [&] { chosen = 4; }},
  };
  Rml::Element* more = find(ui, "#more");
  const LayerId id = openMenu({.anchor = more, .align = Align::End}, items);
  ui.step(0.02);
  CHECK(Overlays::get().isOpen(id));
  Rml::Element* menu = find(ui, ".overlays .menu");
  CHECK(menu != nullptr);
  if (menu) {
    // Below the button, right edges lined up.
    const dom::Rect button = dom::rectOf(more), box = dom::rectOf(menu);
    CHECK(box.y >= button.bottom());
    CHECK(std::abs(box.right() - button.right()) < 1);
  }
  typeIntoMenu(id, In::KI_R);
  CHECK_EQ(text(ui, ".menu__item[data-active] .menu__label"), "Rename");
  key(ui, In::KI_DOWN); // past the disabled row and the line
  CHECK_EQ(text(ui, ".menu__item[data-active] .menu__label"), "Delete");
  key(ui, In::KI_RETURN);
  ui.step(0.02);
  CHECK_EQ(chosen, 4);
  CHECK(!Overlays::get().isOpen(id));

  // Opening it again for the same anchor closes it.
  const LayerId again = openMenu({.anchor = more}, items);
  ui.step(0.02);
  click(ui, "#more");
  CHECK(!Overlays::get().isOpen(again));
  CHECK_EQ(count(ui, ".overlays .menu"), 0);

  // A right click opens the context menu of the gallery at the mouse.
  const Rml::Vector2f at = centre(find(ui, ".g-part h2"));
  clickAt(ui, at, 1);
  ui.step(0.02);
  menu = find(ui, ".overlays .menu");
  CHECK(menu != nullptr);
  if (menu) {
    CHECK_EQ(attribute(ui, ".overlays .menu", "data-shard-component"), "context-menu");
    CHECK(std::abs(dom::rectOf(menu).x - at.x) < 2);
  }
  key(ui, In::KI_ESCAPE);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".overlays .menu"), 0);
}

void testDialogs(Runtime& ui)
{
  click(ui, "#dialog");
  ui.step(0.02);
  CHECK_EQ(count(ui, ".modal"), 1);
  CHECK_EQ(attribute(ui, ".modal", "data-shard-component"), "modal");
  // The first field has the focus, and Tab stays inside the dialog.
  CHECK_EQ(focused(ui), "input#gallery-name");
  Rml::Element* modal = find(ui, ".modal");
  for (int i = 0; i < 8; ++i) {
    key(ui, In::KI_TAB);
    Rml::Element* focus = ui.context().GetFocusElement();
    CHECK(focus && modal && (focus == modal || focus->Closest(".modal") == modal));
  }
  key(ui, In::KI_TAB, In::KM_SHIFT);
  CHECK(ui.context().GetFocusElement()->Closest(".modal") == modal);
  // Page shortcuts wait while the dialog is open.
  key(ui, In::KI_S, In::KM_CTRL);
  CHECK_EQ(count(ui, ".toast"), 0);
  // Esc cancels and the focus goes back to the button that opened it.
  key(ui, In::KI_ESCAPE);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".modal"), 0);
  CHECK_EQ(focused(ui), "button#dialog");

  // Enter confirms, after the fields are checked.
  click(ui, "#dialog");
  ui.step(0.02);
  click(ui, "#gallery-memory input");
  key(ui, In::KI_A, In::KM_CTRL);
  type(ui, "lots");
  key(ui, In::KI_RETURN);
  CHECK_EQ(count(ui, ".modal"), 1);
  CHECK_EQ(attribute(ui, "#gallery-memory", "data-shard-state"), "invalid");
  key(ui, In::KI_A, In::KM_CTRL);
  type(ui, "1024");
  key(ui, In::KI_RETURN);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".modal"), 0);
  CHECK_EQ(count(ui, ".toast"), 1);
  CHECK_EQ(text(ui, ".toast .toast__text span"), "Added Half-Life 2");

  // A destructive confirm: Enter means Cancel.
  click(ui, "#confirm");
  ui.step(0.02);
  key(ui, In::KI_RETURN);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".modal"), 0);
  CHECK_EQ(attribute(ui, "#confirm", "data-answer"), "no");
  Answer answer = Answer::Cancel;
  int answers = 0;
  confirm({.title = "Leave?", .text = "Changes are lost.", .confirm = "Leave", .alternative = "Save first"}, [&](Answer a) {
    answer = a;
    ++answers;
  });
  ui.step(0.02);
  key(ui, In::KI_RETURN);
  ui.step(0.02);
  CHECK(answer == Answer::Confirm);
  confirm({.title = "Leave?", .alternative = "Save first"}, [&](Answer a) {
    answer = a;
    ++answers;
  });
  ui.step(0.02);
  click(ui, ".modal button[data-answer=\"alternative\"]");
  ui.step(0.02);
  CHECK(answer == Answer::Alternative);
  CHECK_EQ(answers, 2);
}

void testToasts(Runtime& ui)
{
  ui.step(4);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".toast"), 0);
  toast("One");
  toast("Two", ToastKind::Error);
  toast("Three");
  toast("Four", ToastKind::Ok);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".toast"), 3); // the oldest made room
  CHECK_EQ(count(ui, ".toast[data-shard-state=\"error\"]"), 1);
  CHECK_EQ(attribute(ui, ".toast", "data-shard-component"), "toast");
  ui.step(4);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".toast"), 1); // errors stay until dismissed
  click(ui, ".toast__close");
  ui.step(0.02);
  CHECK_EQ(count(ui, ".toast"), 0);
}

void testTooltips(Runtime& ui)
{
  clickAt(ui, {5, 700}); // nothing focused
  Rml::Element* button = reveal(ui, "button[title][data-shortcut]");
  moveTo(ui, centre(button));
  ui.step(0.02);
  ui.step(0.3);
  CHECK(!find(ui, ".tooltip") || !find(ui, ".tooltip")->IsVisible());
  ui.step(0.3);
  ui.step(0.02);
  Rml::Element* tip = find(ui, ".tooltip");
  CHECK(tip && tip->IsVisible());
  CHECK_EQ(text(ui, ".tooltip .tooltip__text"), "Saves everything on this page");
  CHECK_EQ(text(ui, ".tooltip .tooltip__shortcut"), "Ctrl+S");
  moveTo(ui, {5, 700});
  ui.step(0.02);
  CHECK(!find(ui, ".tooltip")->IsVisible());
}

void testShortcuts(Runtime& ui)
{
  int fired = 0;
  Rml::Element* page = find(ui, "[data-shard-page=\"gallery\"]");
  auto plain = ui.shortcuts().add("K", page, [&] { ++fired; });
  auto save = ui.shortcuts().add("Ctrl+K", page, [&] { fired += 10; });
  clickAt(ui, {5, 700});
  key(ui, In::KI_K);
  CHECK_EQ(fired, 1);
  // While typing, the letter is text; Ctrl+K is not.
  click(ui, "input.g-text");
  key(ui, In::KI_K);
  CHECK_EQ(fired, 1);
  key(ui, In::KI_K, In::KM_CTRL);
  CHECK_EQ(fired, 11);
  // A slider uses the arrow keys itself.
  auto left = ui.shortcuts().add("Left", page, [&] { fired += 100; });
  find(ui, "#volume")->Focus(true);
  key(ui, In::KI_LEFT);
  CHECK_EQ(fired, 11);
  clickAt(ui, {5, 700});
  key(ui, In::KI_LEFT);
  CHECK_EQ(fired, 111);
  // Held keys repeat only if asked to; the repeats are still used up.
  Rml::Dictionary parameters;
  parameters["key_identifier"] = static_cast<int>(In::KI_K);
  Rml::Event held(page, Rml::EventId::Keydown, "keydown", parameters, true);
  CHECK(ui.shortcuts().handle(held, true));
  CHECK_EQ(fired, 111);
  auto repeating = ui.shortcuts().add("J", page, [&] { ++fired; }, {.repeat = true});
  parameters["key_identifier"] = static_cast<int>(In::KI_J);
  Rml::Event heldJ(page, Rml::EventId::Keydown, "keydown", parameters, true);
  CHECK(ui.shortcuts().handle(heldJ, true));
  CHECK_EQ(fired, 112);
  // Gone with the handle.
  plain.reset();
  key(ui, In::KI_K);
  CHECK_EQ(fired, 112);
}


void testGridGeometry()
{
  CHECK_EQ(idealColumnWidth(1200), 250.f);
  CHECK_EQ(idealColumnWidth(2400), 285.f);
  CHECK_EQ(idealColumnWidth(5000), 320.f);
  CHECK_EQ(gridColumns(1314), 5);
  CHECK_EQ(gridColumns(120), 1);
  CHECK_EQ(gridColumns(3392), 11); // a 3440 wide window
  CHECK_EQ(gridColumns(0), 1);

  GridGeometry g;
  g.build({{"A", 3}, {"", 0}, {"B", 7}}, {.columns = 3, .cellWidth = 100, .cellHeight = 80, .gapX = 10, .gapY = 10, .headingHeight = 40});
  CHECK_EQ(g.sections().size(), size_t{2}); // the empty one is left out
  CHECK_EQ(g.sections()[1].top, 130.f);
  CHECK_EQ(g.sections()[1].rowsTop, 170.f);
  CHECK_EQ(g.height(), 430.f);
  CHECK_EQ(g.cellY(3), 170.f);
  CHECK_EQ(g.cellX(4), 110.f);
  CHECK_EQ(g.cellY(9), 350.f);
  CHECK_EQ(g.moveRows(0, 1), size_t{3});
  CHECK_EQ(g.moveRows(2, 1), size_t{5});
  CHECK_EQ(g.moveRows(9, -1), size_t{6});
  CHECK_EQ(g.moveRows(5, -1), size_t{2});
  CHECK_EQ(g.moveRows(3, -1), size_t{0});
  CHECK_EQ(g.moveRows(8, 1), size_t{9}); // the last row is shorter
  CHECK_EQ(g.moveRows(9, 5), size_t{9});
  CHECK_EQ(g.itemAt(50, 50), size_t{0});
  CHECK_EQ(g.itemAt(105, 50), size_t{10}); // a gap
  CHECK_EQ(g.itemAt(50, 10), size_t{10});  // a heading
  CHECK_EQ(g.itemAt(250, 360), size_t{10}); // past the last item
  size_t first = 0, end = 0;
  g.visible(0, 100, first, end);
  CHECK_EQ(first, size_t{0});
  CHECK_EQ(end, size_t{3});
  g.visible(150, 260, first, end);
  CHECK_EQ(first, size_t{3});
  CHECK_EQ(end, size_t{6});
  g.visible(500, 600, first, end);
  CHECK_EQ(first, end);
}

void testGrid(Runtime& ui)
{
  ui.router().go("gallery", {{"tab", "grid"}});
  ui.step(0.02);
  ui.step(0.02);
  GridElement* grid = GridElement::from(find(ui, "#grid"));
  CHECK(grid != nullptr);
  if (!grid)
    return;
  CHECK_EQ(grid->geometry().size(), size_t{10000});
  CHECK(grid->geometry().metrics().columns >= 3);
  CHECK(grid->cellCount() > 0 && grid->cellCount() < 120);
  CHECK_EQ(count(ui, "#grid .grid__heading"), static_cast<int>(std::count_if(grid->geometry().sections().begin(), grid->geometry().sections().end(), [&](const auto& s) {
             return s.top < grid->GetScrollTop() + grid->GetClientHeight() * 1.5f;
           })));

  // Clicks select, Shift extends, Ctrl adds.
  click(ui, "#grid .grid__cell");
  CHECK_EQ(grid->selectedCount(), size_t{1});
  CHECK_EQ(grid->active(), size_t{0});
  const auto& m = grid->geometry().metrics();
  const Rml::Vector2f origin = grid->GetAbsoluteOffset(Rml::BoxArea::Content);
  auto cellAt = [&](size_t index) {
    return Rml::Vector2f(origin.x + grid->geometry().cellX(index) + m.cellWidth / 2, origin.y + grid->geometry().cellY(index) + 20 - grid->GetScrollTop());
  };
  moveTo(ui, cellAt(2));
  ui.context().ProcessMouseButtonDown(0, Rml::Input::KM_SHIFT);
  ui.context().ProcessMouseButtonUp(0, Rml::Input::KM_SHIFT);
  ui.step(0.02);
  CHECK_EQ(grid->selectedCount(), size_t{3});
  CHECK_EQ(count(ui, "#grid .grid__cell[aria-selected=\"true\"]"), 3);

  // Keys move the cursor and the selection, and scroll.
  CHECK(ui.context().GetFocusElement() == grid);
  key(ui, In::KI_DOWN);
  CHECK_EQ(grid->active(), grid->geometry().moveRows(2, 1));
  CHECK_EQ(grid->selectedCount(), size_t{1});
  key(ui, In::KI_A, In::KM_CTRL);
  CHECK_EQ(grid->selectedCount(), size_t{10000});
  key(ui, In::KI_ESCAPE);
  CHECK_EQ(grid->selectedCount(), size_t{0});
  key(ui, In::KI_END);
  CHECK_EQ(grid->active(), size_t{9999});
  CHECK(grid->GetScrollTop() > grid->geometry().height() - grid->GetClientHeight() * 2);
  Rml::Element* active = find(ui, "#grid .grid__cell[data-active]");
  CHECK(active != nullptr);
  if (active) {
    const float y = active->GetAbsoluteOffset(Rml::BoxArea::Border).y;
    CHECK(y >= grid->GetAbsoluteOffset(Rml::BoxArea::Padding).y && y + m.cellHeight <= grid->GetAbsoluteOffset(Rml::BoxArea::Padding).y + grid->GetClientHeight() + 1);
  }
  key(ui, In::KI_HOME);
  CHECK_EQ(grid->active(), size_t{0});
  CHECK(grid->GetScrollTop() < 1);
  key(ui, In::KI_NEXT, In::KM_SHIFT);
  CHECK(grid->selectedCount() > static_cast<size_t>(m.columns));

  int opened = -1;
  struct Opened final : Rml::EventListener {
    int* index;
    explicit Opened(int* index) : index(index) {}
    void ProcessEvent(Rml::Event& event) override { *index = event.GetParameter<int>("index", -2); }
  } listener(&opened);
  grid->AddEventListener("activate", &listener);
  key(ui, In::KI_RETURN);
  CHECK_EQ(static_cast<size_t>(opened), grid->active());
  grid->RemoveEventListener("activate", &listener);

  // The heading of the day at the top stays there.
  const auto& sections = grid->geometry().sections();
  const auto& long_ = *std::max_element(sections.begin(), sections.end(), [](const auto& a, const auto& b) { return a.rows < b.rows; });
  grid->SetScrollTop(long_.rowsTop + m.cellHeight);
  ui.step(0.02);
  Rml::Element* stuck = find(ui, "#grid .grid__heading[data-stuck]");
  CHECK(stuck != nullptr);
  if (stuck)
    CHECK(std::abs(stuck->GetAbsoluteOffset(Rml::BoxArea::Border).y - grid->GetAbsoluteOffset(Rml::BoxArea::Padding).y) < 1);

  // Scrolling keeps the element count small: small steps as with the wheel,
  // then jumps across the whole list. The times include drawing on the CPU.
  using Clock = std::chrono::steady_clock;
  size_t most = 0;
  auto scroll = [&](const char* what, float from, float step, int frames) {
    double slowest = 0, total = 0;
    for (int i = 0; i < frames; ++i) {
      const auto start = Clock::now();
      grid->SetScrollTop(from + step * static_cast<float>(i));
      ui.step(1.0 / 60);
      const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
      slowest = std::max(slowest, ms);
      total += ms;
      most = std::max(most, grid->cellCount());
    }
    std::printf("grid, %s: %.2f ms average, %.2f ms slowest over %d frames\n", what, total / frames, slowest, frames);
  };
  scroll("40px steps", 0, 40, 120);
  scroll("jumps", 0, grid->geometry().height() / 200, 200);
  std::printf("grid: at most %zu cells for 10,000 items\n", most);
  CHECK(most < 120);

  // The list is the same items in one column.
  ui.router().go("gallery", {{"tab", "list"}});
  ui.step(0.02);
  ui.step(0.02);
  CHECK_EQ(grid->geometry().metrics().columns, 1);
  CHECK(grid->IsClassSet("grid--list"));
  ui.router().go("gallery", {{"tab", "all"}});
  ui.step(0.02);
}

// A page that goes down, with a row in it that goes sideways.
void testScrollBars(Runtime& ui)
{
  Rml::Element* page = dom::add(ui.document(), "div");
  page->SetId("bars");
  page->SetAttribute("style", "position: absolute; left: 0; top: 0; width: 400dp; height: 300dp; z-index: 2000; overflow: hidden auto;");
  page->SetInnerRML("<div style=\"height: 100dp;\"></div>"
                    "<div id=\"bars-row\" style=\"height: 100dp; overflow: auto hidden;\"><div style=\"width: 900dp; height: 60dp;\"></div></div>"
                    "<div style=\"height: 900dp;\"></div>");
  Rml::Element* row = page->GetElementById("bars-row");
  ui.step(0.02);
  ScrollBars bars(ui.context());
  const auto point = [&](Rml::Vector2f at) {
    const Runtime::Scope scope(ui);
    moveTo(ui, at);
    bars.pointerMoved({static_cast<int>(at.x), static_cast<int>(at.y)});
  };
  const auto wheel = [&](float steps) {
    const Runtime::Scope scope(ui);
    if (const auto left = bars.wheel({0, steps}))
      ui.context().ProcessMouseWheel(*left, 0);
    ui.step(0.02);
  };
  const auto opacity = [](Rml::Element* of, const char* bar) {
    for (int i = of->GetNumChildren(); i < of->GetNumChildren(true); ++i)
      if (of->GetChild(i)->GetTagName() == bar)
        return of->GetChild(i)->GetProperty<float>("opacity");
    return -1.f;
  };
  CHECK_EQ(opacity(page, "scrollbarvertical"), 0.f);
  point({50, 50});
  ui.step(0.2);
  ui.step(0.2);
  CHECK_EQ(opacity(page, "scrollbarvertical"), 1.f);
  CHECK_EQ(opacity(row, "scrollbarhorizontal"), 0.f);
  // Over the row it is the row's turn.
  point({50, 150});
  for (int i = 0; i < 8; ++i)
    ui.step(0.1); // RmlUi takes no longer steps in a transition
  CHECK_EQ(opacity(page, "scrollbarvertical"), 0.f);
  CHECK_EQ(opacity(row, "scrollbarhorizontal"), 1.f);
  // Left alone it goes, on the bar it stays.
  for (int i = 0; i < 16; ++i)
    ui.step(0.1);
  CHECK_EQ(opacity(row, "scrollbarhorizontal"), 0.f);
  point({50, 193});
  for (int i = 0; i < 8; ++i)
    ui.step(0.4);
  CHECK_EQ(opacity(row, "scrollbarhorizontal"), 1.f);

  // The wheel moves the row to its end, and only then the page.
  point({50, 150});
  const float end = row->GetScrollWidth() - row->GetClientWidth();
  CHECK(end > 400);
  wheel(1);
  CHECK(row->GetScrollLeft() > 50);
  CHECK_EQ(page->GetScrollTop(), 0.f);
  for (int i = 0; i < 12; ++i)
    wheel(1);
  CHECK(std::abs(row->GetScrollLeft() - end) <= 1);
  CHECK_EQ(page->GetScrollTop(), 0.f); // still the same turn of the wheel
  ui.step(0.6);
  wheel(1);
  const float top = page->GetScrollTop();
  CHECK(top > 50 && top < 100);
  // A page on the move takes no notice of the row under the pointer.
  wheel(-1);
  CHECK_EQ(page->GetScrollTop(), 0.f);
  CHECK(std::abs(row->GetScrollLeft() - end) <= 1);
  ui.step(0.6);
  wheel(-1);
  CHECK(row->GetScrollLeft() < end - 50);

  ui.document()->RemoveChild(page);
  ui.step(0.02);
}

void testSuggestions(Runtime& ui)
{
  const std::vector<Suggestion> programs = {{.value = "browser.exe", .detail = "Patch notes"}, {.value = "xbrowse.exe"}, {.value = "notes.exe", .detail = "Browser history"}, {.value = "game.exe"}};
  CHECK(matching(programs, "BROW") == (std::vector<size_t>{0, 1, 2}));
  CHECK(matching(programs, " notes ") == (std::vector<size_t>{2, 0}));
  CHECK_EQ(matching(programs, "").size(), programs.size());
  CHECK(matching(programs, "zzz").empty());

  Rml::Element* box = dom::add(ui.document(), "div");
  box->SetAttribute("style", "position: absolute; left: 40dp; top: 40dp; width: 300dp; z-index: 900;");
  box->SetInnerRML("<input id=\"program\" type=\"text\"/>");
  ui.step(0.02);
  click(ui, "#program");
  std::string chosen;
  Suggestions list;
  const auto open = [&] {
    list.open({.field = find(ui, "#program"),
               .anchor = box,
               .current = "game.exe",
               .valueOf = [](const std::string& typed) { return typed == "game" ? std::string("game.exe") : typed + "!"; },
               .chosen = [&](const std::string& value) { chosen = value; }});
    list.setItems(programs);
    ui.step(0.02);
  };
  const auto marked = [&] {
    Rml::Element* row = find(ui, ".suggest .menu__item[data-active]");
    return row ? dom::textOf(row) : std::string();
  };
  open();
  CHECK(list.isOpen());
  CHECK_EQ(count(ui, ".suggest .menu__item"), 4);
  CHECK_EQ(marked(), std::string("game.exe"));
  key(ui, In::KI_DOWN); // round to the first one
  CHECK_EQ(marked(), std::string("browser.exePatch notes"));
  CHECK_EQ(focused(ui), std::string("input#program"));
  // What is typed goes into the field, the best match is marked.
  type(ui, "brow");
  CHECK_EQ(attribute(ui, "#program", "value"), std::string("brow"));
  list.filter("brow");
  CHECK_EQ(count(ui, ".suggest .menu__item"), 4); // three, and what was typed
  CHECK_EQ(marked(), std::string("browser.exePatch notes"));
  key(ui, In::KI_UP);
  CHECK_EQ(marked(), std::string("Use brow!"));
  key(ui, In::KI_RETURN);
  CHECK(!list.isOpen());
  CHECK_EQ(chosen, std::string("brow!"));
  // It is not offered twice.
  open();
  list.filter("game");
  CHECK_EQ(count(ui, ".suggest .menu__item"), 1);
  ui.step(0.02);
  click(ui, ".suggest .menu__item");
  CHECK_EQ(chosen, std::string("game.exe"));
  CHECK_EQ(focused(ui), std::string("input#program"));
  CHECK_EQ(count(ui, ".suggest"), 0);
  // Escape and a click somewhere else change nothing.
  chosen.clear();
  open();
  key(ui, In::KI_ESCAPE);
  CHECK(!list.isOpen());
  open();
  clickAt(ui, {900, 600});
  CHECK(!list.isOpen());
  CHECK_EQ(chosen, std::string());

  ui.document()->RemoveChild(box);
  ui.step(0.02);
}

} // namespace

void testWidgets(Runtime& ui)
{
  testPlacement();
  testChords();
  testGridGeometry();
  ui.router().go("gallery");
  ui.step(0.02);
  ui.step(0.02);
  testButtons(ui);
  testChoosing(ui);
  testSelect(ui);
  testFields(ui);
  testMenus(ui);
  testSuggestions(ui);
  testScrollBars(ui);
  testDialogs(ui);
  testToasts(ui);
  testTooltips(ui);
  testShortcuts(ui);
  testGrid(ui);
  CHECK_EQ(ui.problems(), 0);
}
