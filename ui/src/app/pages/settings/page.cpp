#include "app/pages/settings/page.h"

#include "app/pages/pages.h"
#include "widgets/dialog.h"
#include "widgets/field.h"
#include "widgets/toast.h"

#include <RmlUi/Core/ComputedValues.h>

#include <algorithm>
#include <cmath>

namespace shard::ui::app {

namespace settings {

namespace {

constexpr float kColumnGap = 48, kGroupGap = 32; // dp

// Hidden by data-if, which sets the property on the element itself. Rows that
// search hides have a class instead.
bool switchedOff(Rml::Element* element, const Rml::Element* top)
{
  for (; element && element != top; element = element->GetParentNode()) {
    const Rml::PropertyMap& own = element->GetLocalStyleProperties();
    if (const auto display = own.find(Rml::PropertyId::Display); display != own.end() && display->second.Get<int>() == static_cast<int>(Rml::Style::Display::None))
      return true;
  }
  return false;
}

bool displayed(Rml::Element* element) { return element->GetComputedValues().display() != Rml::Style::Display::None; }

Rml::ElementList all(Rml::Element* root, const std::string& selector)
{
  Rml::ElementList list;
  root->QuerySelectorAll(list, selector);
  return list;
}

std::string keywords(const Rml::Element* element) { return element->GetAttribute<Rml::String>("data-keywords", ""); }

// Escape in a field brings back the value it stands for.
void revertField(Rml::Element* field)
{
  Rml::Dictionary parameters;
  parameters["key_identifier"] = static_cast<int>(Rml::Input::KI_ESCAPE);
  field->DispatchEvent(Rml::EventId::Keydown, parameters);
}

} // namespace

// --- the frame around the sections -------------------------------------------

void SettingsPage::bind()
{
  alive_ = std::make_shared<int>(0);
  auto& all = services();
  linux_ = all.system().platform() == "linux";
  draft_ = Draft(all.settings().get());
  const int fps = draft().video.fps;
  otherFps_ = fps != 30 && fps != 60 && fps != 120;
  section_ = sectionOr(param("section"), sectionOr(recall("settings.section", std::string())));
  pendingSection_ = section_;

  auto data = model("settings");
  registerTypes(data);
  bindValues(data);
  bindActions(data);
  data.Bind("saving", &saving_);
  data.Bind("invalid", &invalid_);
  data.BindFunc("dirty", [this](Rml::Variant& out) { out = draft_.dirty(); });
  data.BindFunc("save_text", [this](Rml::Variant& out) { out = Rml::String(invalid_ ? "Some values need a correction" : "Unsaved changes"); });
  data.Bind("nothing_found", &nothingFound_);
  data.BindFunc("query", [this](Rml::Variant& out) { out = query_; }, [this](const Rml::Variant& in) {
    query_ = in.Get<Rml::String>();
    filterStale_ = true;
  });
  model_ = data.GetModelHandle();

  keep(all.settings().changed.subscribe([this](const contract::Settings& next) {
    draft_.savedElsewhere(next);
    refresh();
  }));
  keep(all.storage().changed.subscribe([this](const auto&) { refresh(); }));
  keep(all.capture().changed.subscribe([this](const auto&) { showShortcuts(); }));
  keep(all.capture().recordingPriorityChanged.subscribe([this](const auto&) { refresh(); }));
  keep(all.hotkeys().changed.subscribe([this](const auto&) { showShortcuts(); }));
  keep(all.library().importProgress.subscribe([this](const contract::LibraryImportProgress& progress) {
    importRunning_ = true;
    importPercent_ = progress.total > 0 ? static_cast<float>(100.0 * progress.completed / progress.total) : 0;
    importText_ = progress.total > 0 ? "Importing " + std::to_string(std::min(progress.completed + 1, progress.total)) + " of " + std::to_string(progress.total)
                                     : "Looking for videos";
    importName_ = progress.currentName;
    refresh();
  }));
  if (sources().themes)
    keep(sources().themes->changed.subscribe([this] { refresh(); }));
  keep(sources().updates->changed.subscribe([this](const auto&) { refresh(); }));
  keep(runtime().onLayout([this] { return layout(); }));
  // The core knows the devices; it may still be starting, or start again.
  keep(all.core().statusChanged.subscribe([this, was = all.core().status().phase](const services::CoreStatus& status) mutable {
    if (std::exchange(was, status.phase) != status.phase && status.phase == services::CorePhase::Ready)
      loadLists();
  }));
  refresh();
  loadLists();
}

void SettingsPage::mounted()
{
  scroll_ = find("#settings-scroll");
  nav_ = find("#settings-nav");
  on(nav_, "click", [this](Rml::Event& event) {
    for (Rml::Element* e = event.GetTargetElement(); e && e != nav_; e = e->GetParentNode())
      if (const auto id = e->GetAttribute<Rml::String>("data-section", ""); !id.empty()) {
        query_.clear();
        filterStale_ = true;
        model_.DirtyVariable("query");
        pendingSection_ = id;
      }
  });
  early_.add(find("#settings-search"), "keydown", [this](Rml::Event& event) {
    const auto key = event.GetParameter("key_identifier", 0);
    if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER) {
      event.StopPropagation();
      jumpToFirstMatch();
    }
  }, true);
  on(root(), "validity", [this](Rml::Event&) { checkFields(); });
  shortcut("Ctrl+S", [this] { save(); }, {.whileTyping = true});
  shortcut("Ctrl+F", [this] {
    if (auto* field = dynamic_cast<FieldElement*>(find("#settings-search")))
      field->focusInput(true);
  }, {.whileTyping = true});
  listen();
}

void SettingsPage::unmounted()
{
  endCapture();
  programs_.close();
  services().sounds().stop();
  early_.clear();
  alive_.reset();
}

void SettingsPage::paramsChanged()
{
  if (const auto id = sectionOr(param("section"), ""); !id.empty())
    pendingSection_ = id;
}

bool SettingsPage::mayLeave(Leaving, std::function<void()> leave) { return askAboutChanges(std::move(leave)); }

bool SettingsPage::askAboutChanges(std::function<void()> proceed)
{
  commitTyping();
  if (!draft_.dirty())
    return true;
  if (Overlays::get().isOpen(leaveQuestion_))
    return false;
  leaveQuestion_ = confirm({.title = "Save your changes?",
                            .text = "Some settings were changed and not saved.",
                            .confirm = "Save changes",
                            .alternative = "Discard changes",
                            .owner = root()},
                           [this, proceed = std::move(proceed)](Answer answer) {
                             if (answer == Answer::Confirm) {
                               save(proceed);
                             } else if (answer == Answer::Alternative) {
                               discard();
                               proceed();
                             }
                           });
  return false;
}

// --- the draft ---------------------------------------------------------------

void SettingsPage::edit(const std::function<void(contract::Settings&)>& change)
{
  draft_.edit(change);
  refresh();
}

void SettingsPage::applyNow(const std::function<void(contract::Settings&)>& change)
{
  contract::Settings next = draft_.saved();
  change(next);
  draft_.savedElsewhere(next); // shown at once, taken back if it fails
  refresh();
  services().settings().save(next, safe([this](services::Result<contract::Settings> result) {
    if (!result)
      toast(result.error(), ToastKind::Error);
    draft_.savedElsewhere(result ? result.value() : services().settings().get());
    refresh();
  }));
}

void SettingsPage::save(std::function<void()> then)
{
  commitTyping();
  if (saving_ || !draft_.dirty())
    return;
  // Fields that are not on the page right now have nothing to say.
  for (Rml::Element* field : all(root(), ".field"))
    if (!switchedOff(field, root()) && !finishFields(field)) {
      query_.clear(); // the search may hide it
      filterStale_ = true;
      refresh();
      return;
    }
  saving_ = true;
  refresh();
  const contract::Settings request = draft();
  services().settings().save(request, safe([this, request, then = std::move(then)](services::Result<contract::Settings> result) {
    saving_ = false;
    if (result)
      draft_.savedAs(request, result.value());
    else
      toast(result.error(), ToastKind::Error);
    refresh();
    if (result && then)
      then();
  }));
}

void SettingsPage::discard()
{
  endCapture();
  typedApp_.reset();
  captureError_.clear();
  draft_.discard();
  const int fps = draft().video.fps;
  otherFps_ = fps != 30 && fps != 60 && fps != 120;
  for (Rml::Element* field : all(root(), ".field"))
    if (field->GetId() != "settings-search" && field->GetId() != "theme-search")
      revertField(field);
  refresh();
}

void SettingsPage::refresh()
{
  showThemes();
  showEncoders();
  showSources();
  showShortcuts();
  showStorage();
  showPriority();
  showUpdate();
  filterStale_ = filterStale_ || !query_.empty();
  if (model_)
    model_.DirtyAllVariables();
}

std::vector<Rml::Element*> SettingsPage::invalidFields()
{
  std::vector<Rml::Element*> fields;
  for (Rml::Element* field : all(root(), ".field[data-shard-state=\"invalid\"]"))
    if (switchedOff(field, root()))
      revertField(field);
    else
      fields.push_back(field);
  return fields;
}

void SettingsPage::checkFields()
{
  const bool invalid = !invalidFields().empty();
  if (invalid == invalid_)
    return;
  invalid_ = invalid;
  model_.DirtyVariable("invalid");
  model_.DirtyVariable("save_text");
}

// --- search ------------------------------------------------------------------

bool SettingsPage::filterRows()
{
  bool changed = false, any = false;
  const auto flag = [&](Rml::Element* element, const char* name, bool on) {
    if (element->HasAttribute(name) != on) {
      dom::flag(element, name, on);
      changed = true;
    }
  };
  const auto hide = [&](Rml::Element* element, bool hidden) {
    if (element->IsClassSet("filtered") == hidden)
      return;
    element->SetClass("filtered", hidden);
    changed = true;
  };
  for (Rml::Element* section : all(scroll_, ".settings-section")) {
    const std::string id = section->GetAttribute<Rml::String>("data-section", "");
    std::string label;
    for (const Section& known : sections())
      if (id == known.id)
        label = known.label;
    bool sectionShown = false;
    for (Rml::Element* card : all(section, ".card")) {
      const std::string group = label + " " + dom::textOf(card->QuerySelector(".card__head")) + " " + keywords(card);
      const bool whole = matches(query_, group);
      bool shown = whole;
      for (Rml::Element* row : all(card, ".row")) {
        const bool note = row->IsClassSet("row--note");
        const bool match = whole || (!note && matches(query_, group + " " + dom::textOf(row) + " " + keywords(row)));
        hide(row, !match);
        shown = shown || (match && !switchedOff(row, card));
      }
      hide(card, !shown);
      sectionShown = sectionShown || (shown && !switchedOff(card, section));
    }
    hide(section, !sectionShown);
    flag(section, "data-first", sectionShown && !any); // has no line above it
    any = any || sectionShown;
    if (Rml::Element* item = nav_->QuerySelector("[data-section=\"" + id + "\"]"))
      dom::flag(item, "data-empty", !sectionShown);
  }
  if (nothingFound_ == any) {
    nothingFound_ = !any;
    model_.DirtyVariable("nothing_found");
  }
  return changed;
}

void SettingsPage::jumpToFirstMatch()
{
  if (query_.empty())
    return;
  for (Rml::Element* row : all(scroll_, ".row")) {
    if (!displayed(row) || row->IsClassSet("filtered") || row->IsClassSet("row--note") || !row->IsVisible(true))
      continue;
    query_.clear();
    filterRows();
    model_.DirtyVariable("query");
    runtime().context().Update();
    row->ScrollIntoView({Rml::ScrollAlignment::Center, Rml::ScrollAlignment::Nearest, Rml::ScrollBehavior::Instant});
    if (const auto stops = tabStops(row); !stops.empty())
      stops.front()->Focus(true);
    return;
  }
}

// --- layout ------------------------------------------------------------------

bool SettingsPage::layout()
{
  if (!scroll_)
    return false;
  bool changed = false;
  if (std::exchange(filterStale_, false))
    changed = filterRows();
  if (invalid_)
    checkFields(); // the field may be off the page now
  if (placeGroups() || changed) {
    runtime().requestFrame(); // in case this frame runs out of rounds
    return true;
  }
  if (!themeShown_)
    showChosenTheme();
  if (!pendingSection_.empty())
    showSection(std::exchange(pendingSection_, {}));
  return followScroll();
}

// Puts the groups of a section into columns. RmlUi has no grid, and rows of a
// wrapping flexbox would leave holes below the short groups.
bool SettingsPage::placeGroups()
{
  const float scale = runtime().scale();
  bool changed = false;
  for (Rml::Element* groups : all(scroll_, ".groups")) {
    const float width = groups->GetBox().GetSize(Rml::BoxArea::Content).x;
    if (width <= 0)
      continue;
    const int columns = columnsFor(width / scale);
    const float gap = kColumnGap * scale, column = std::floor((width - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns));
    std::vector<Rml::Element*> cards;
    std::vector<Block> blocks;
    bool moved = false;
    for (int i = 0; i < groups->GetNumChildren(); ++i) {
      Rml::Element* card = groups->GetChild(i);
      if (!displayed(card))
        continue;
      const int span = std::min(card->GetAttribute("data-span", 1), columns);
      moved = dom::setPixels(card, Rml::PropertyId::Width, column * static_cast<float>(span) + gap * static_cast<float>(span - 1)) || moved;
      cards.push_back(card);
      blocks.push_back({span, card->GetBox().GetSize(Rml::BoxArea::Border).y});
    }
    // A group stays in its column when one above it grows by a line; only
    // another number of columns or other groups deal them out again.
    Arrangement& arrangement = arrangements_[groups];
    const bool settled = arrangement.columns == columns && arrangement.cards == cards;
    for (size_t i = 0; settled && i < cards.size(); ++i)
      blocks[i].column = arrangement.places[i];
    std::vector<Place> places;
    const float height = flow(blocks, columns, kGroupGap * scale, places);
    for (size_t i = 0; i < cards.size(); ++i) {
      moved = dom::setPixels(cards[i], Rml::PropertyId::Left, (column + gap) * static_cast<float>(places[i].column)) || moved;
      moved = dom::setPixels(cards[i], Rml::PropertyId::Top, places[i].top) || moved;
    }
    moved = dom::setPixels(groups, Rml::PropertyId::Height, height) || moved;
    if (!settled && !moved) { // the heights are the real ones now
      arrangement = {columns, std::move(cards), {}};
      for (const Place& place : places)
        arrangement.places.push_back(place.column);
    }
    changed = changed || moved;
  }
  return changed;
}

// The row of themes starts at the one in use.
void SettingsPage::showChosenTheme()
{
  Rml::Element* item = scroll_->QuerySelector(".theme[aria-checked=\"true\"]");
  item = item ? item->GetParentNode() : nullptr;
  Rml::Element* row = item ? item->GetParentNode() : nullptr;
  if (!row || row->GetClientWidth() <= 0)
    return;
  themeShown_ = true;
  row->SetScrollLeft(std::max(0.f, item->GetOffsetLeft() + (item->GetOffsetWidth() - row->GetClientWidth()) / 2));
}

void SettingsPage::showSection(const std::string& id)
{
  Rml::Element* section = scroll_->QuerySelector(".settings-section[data-section=\"" + id + "\"]");
  if (!section)
    return;
  const float top = section->GetAbsoluteOffset(Rml::BoxArea::Border).y - scroll_->GetAbsoluteOffset(Rml::BoxArea::Content).y;
  scroll_->SetScrollTop(scroll_->GetScrollTop() + top);
  // Short sections at the end cannot reach the top, so the list shows what was
  // chosen until the user scrolls away from here.
  pinnedSection_ = id;
  pinnedAt_ = scroll_->GetScrollTop();
}

// The section list shows where the page is.
bool SettingsPage::followScroll()
{
  const float at = scroll_->GetScrollTop();
  if (!pinnedSection_.empty() && std::abs(at - pinnedAt_) > 1)
    pinnedSection_.clear();
  std::string now = pinnedSection_;
  if (now.empty()) {
    const float height = scroll_->GetClientHeight();
    const bool end = at + height >= scroll_->GetScrollHeight() - 1;
    const float probe = scroll_->GetAbsoluteOffset(Rml::BoxArea::Border).y + (end ? height : height * 0.25f);
    for (Rml::Element* section : all(scroll_, ".settings-section"))
      if (displayed(section) && (now.empty() || section->GetAbsoluteOffset(Rml::BoxArea::Border).y <= probe))
        now = section->GetAttribute<Rml::String>("data-section", "");
  }
  if (now.empty())
    now = section_;
  if (now == section_ && root()->GetAttribute<Rml::String>("data-shard-section", "") == now)
    return false;
  section_ = now;
  remember("settings.section", section_);
  root()->SetAttribute("data-shard-section", section_);
  for (int i = 0; i < nav_->GetNumChildren(); ++i) {
    Rml::Element* item = nav_->GetChild(i);
    const bool current = item->GetAttribute<Rml::String>("data-section", "") == section_;
    if (!current) {
      item->RemoveAttribute("aria-current");
      continue;
    }
    item->SetAttribute("aria-current", "true");
    // The row of tabs in a narrow window scrolls along.
    if (nav_->GetScrollWidth() > nav_->GetClientWidth())
      nav_->SetScrollLeft(item->GetOffsetLeft() - (nav_->GetClientWidth() - item->GetOffsetWidth()) / 2);
  }
  return true;
}

} // namespace settings

void registerSettingsPage(Runtime& runtime)
{
  const bool samples = runtime.options().offscreen || (runtime.fixture().is_object() && runtime.fixture().contains("scenario"));
  const std::string scenario = runtime.fixture().is_object() ? runtime.fixture().value("scenario", "") : "";
  settings::fillSources(samples, scenario);
  runtime.addStyle("rcss/settings.rcss");
  runtime.router().add("settings", [] { return std::make_unique<settings::SettingsPage>(); });
}

} // namespace shard::ui::app
