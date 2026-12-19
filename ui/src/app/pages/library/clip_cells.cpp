#include "app/pages/library/clip_cells.h"

#include "app/app.h"
#include "app/format.h"
#include "widgets/dom.h"

namespace shard::ui::app {

namespace {

// The order the parts are created in, so that fill() finds them by position.
enum ThumbPart { Placeholder, Image, Source, Corner, Play, Star };
enum CornerPart { Lag, Duration };
enum CellPart { Thumb, Details, RowType, RowGame, RowDate, RowLength, RowSize, RowMore };
enum DetailPart { Heading, Meta, Error, File };

Rml::Element* action(Rml::Element* parent, const char* classes, const char* icon, const char* name, const char* label)
{
  Rml::Element* button = dom::add(parent, "button", classes);
  button->SetAttribute("variant", "icon");
  button->SetAttribute("icon", icon);
  button->SetAttribute("data-action", name);
  button->SetAttribute("aria-label", label);
  return button;
}

// "Delete this clip?", over the picture or the row.
void showConfirmation(Rml::Element* cell, bool shown, bool deleting)
{
  Rml::Element* last = cell->GetLastChild();
  const bool there = last && last->IsClassSet("clip__confirm");
  if (!shown) {
    if (there)
      cell->RemoveChild(last);
    return;
  }
  if (!there) {
    last = dom::addSlot(cell, "div", "clip-delete-confirmation", "clip__confirm");
    dom::setText(dom::add(last, "span"), "Delete this clip?");
    for (const bool confirm : {false, true}) {
      Rml::Element* button = dom::add(last, "button", "btn--small");
      button->SetAttribute("variant", confirm ? "danger" : "default");
      button->SetAttribute("data-action", confirm ? "delete-confirm" : "delete-cancel");
      dom::setText(button, confirm ? "Delete" : "Cancel");
    }
  }
  dom::flag(last->GetChild(1), "disabled", deleting);
  dom::flag(last->GetChild(2), "loading", deleting);
}

} // namespace

std::vector<GridSection> ClipCells::sections() const
{
  std::vector<GridSection> out;
  for (const ClipList::Section& section : list_.sections())
    out.push_back({section.heading, section.count, std::to_string(section.count)});
  return out;
}

void ClipCells::create(Rml::Element* cell)
{
  cell->SetClass("clip", true);
  cell->SetAttribute("data-shard-component", "clip");

  Rml::Element* thumb = dom::addSlot(cell, "div", "clip-thumbnail", "clip__thumb");
  dom::add(dom::addSlot(thumb, "div", "clip-placeholder", "clip__placeholder"), "shard-icon")->SetAttribute("name", "film");
  dom::addSlot(thumb, "shard-image", "clip-image");
  dom::addSlot(thumb, "span", "clip-source", "clip__badge clip__source");
  Rml::Element* corner = dom::add(thumb, "div", "clip__corner");
  dom::add(dom::addSlot(corner, "span", "clip-lag", "clip__badge clip__lag"), "shard-icon")->SetAttribute("name", "warning");
  dom::addSlot(corner, "span", "clip-duration", "clip__badge clip__duration");
  Rml::Element* play = action(thumb, "clip__play", "play-filled", "play", "Play");
  play->SetAttribute("data-shard-slot", "clip-play");
  play->SetAttribute("data-shortcut", "Enter");
  action(thumb, "clip__star", "star", "favorite", "");

  Rml::Element* details = dom::addSlot(cell, "div", "clip-details", "clip__details");
  Rml::Element* heading = dom::addSlot(details, "div", "clip-heading", "clip__heading");
  dom::addSlot(heading, "div", "clip-title", "clip__title ellipsis")->SetAttribute("data-dblclick", "");
  if (!rows)
    action(dom::addSlot(heading, "div", "clip-actions", "clip__actions"), "clip__more", "more", "menu", "More actions");
  Rml::Element* meta = dom::add(details, "div", "clip__meta");
  dom::add(meta, "span", "clip__what ellipsis");
  if (!rows)
    dom::addSlot(meta, "span", "clip-date", "clip__when");
  dom::addSlot(details, "div", "clip-error", "clip__error ellipsis");
  // The title of a card has it as a tooltip; a theme may show it.
  dom::addSlot(details, "div", "clip-filename", "clip__file ellipsis");

  if (rows) {
    dom::add(cell, "div", "clip__cell clip__cell--type");
    dom::add(cell, "div", "clip__cell clip__cell--game ellipsis");
    dom::addSlot(cell, "div", "clip-date", "clip__cell clip__cell--date");
    dom::add(cell, "div", "clip__cell clip__cell--length");
    dom::addSlot(cell, "div", "clip-size", "clip__cell clip__cell--size");
    action(dom::addSlot(cell, "div", "clip-actions", "clip__actions"), "clip__more", "more", "menu", "More actions");
  }
}

void ClipCells::fill(Rml::Element* cell, size_t index)
{
  const contract::ClipRecord& clip = list_[index];
  const bool favorite = clip.protectedClip != 0;
  const std::string length = clock(clip.durationMs / 1000), when = list_.dateTime(clip.createdAt);
  dom::attribute(cell, "data-source", clip.source);
  dom::attribute(cell, "data-favorite", favorite ? "true" : "false");
  dom::attribute(cell, "aria-label", list_.title(clip) + ", " + when);

  Rml::Element* thumb = cell->GetChild(Thumb);
  dom::flag(thumb->GetChild(Placeholder), "data-hidden", !clip.thumb.empty());
  dom::attribute(thumb->GetChild(Image), "src", clip.thumb);
  const char* kind = clip.source == "recording" ? "Recording" : clip.source == "edited" ? "Edit" : "";
  dom::setText(thumb->GetChild(Source), kind);
  dom::flag(thumb->GetChild(Source), "data-hidden", !*kind);
  Rml::Element* corner = thumb->GetChild(Corner);
  const std::string lag = services::clipLagText(clip);
  dom::flag(corner->GetChild(Lag), "data-hidden", lag.empty());
  dom::attribute(corner->GetChild(Lag), "data-shard-state", clip.lag ? clip.lag->cause : "");
  dom::attribute(corner->GetChild(Lag), "title", lag);
  dom::setText(corner->GetChild(Duration), length);
  Rml::Element* star = thumb->GetChild(Star);
  dom::attribute(star, "icon", favorite ? "star-filled" : "star");
  dom::attribute(star, "aria-label", favorite ? "Remove from favorites" : "Favorite. Keeps the clip from being deleted automatically.");
  dom::attribute(star, "title", star->GetAttribute<Rml::String>("aria-label", ""));
  dom::attribute(star, "aria-pressed", favorite ? "true" : "false");

  const auto failed = errors.find(clip.id);
  const bool renaming = name.place == NameEdit::Place::Card && name.id == clip.id;
  const std::string error = renaming && !name.problem.empty() ? name.problem : failed != errors.end() ? failed->second : std::string();
  Rml::Element* details = cell->GetChild(Details);
  Rml::Element* title = details->GetChild(Heading)->GetChild(0);
  const std::string game = services::clipDisplayName(clip);
  dom::setText(title, rows ? ClipList::stem(clip) : list_.title(clip));
  dom::attribute(title, "title", services::clipFileName(clip));
  showNameField(title, renaming ? &name : nullptr);
  Rml::Element* meta = details->GetChild(Meta);
  dom::flag(meta, "data-hidden", !error.empty());
  dom::setText(meta->GetChild(0), rows ? game : list_.detail(clip));
  if (!rows) {
    dom::attribute(meta->GetChild(0), "data-shard-slot", list_.titleIsGame(clip) ? "clip-size" : "clip-game");
    dom::setText(meta->GetChild(1), "\xc2\xb7 " + list_.moment(clip));
    const std::string age = services::relativeAge(nowMs() - clip.createdAt);
    dom::attribute(meta, "title", when + (age.empty() ? "" : ", " + age) + ", " + bytesShort(clip.sizeBytes));
  }
  dom::setText(details->GetChild(File), services::clipFileName(clip));
  dom::setText(details->GetChild(Error), error);
  dom::attribute(details->GetChild(Error), "title", error);
  dom::flag(details->GetChild(Error), "data-hidden", error.empty());

  if (rows) {
    dom::setText(cell->GetChild(RowType), *kind ? kind : "Clip");
    dom::setText(cell->GetChild(RowGame), game);
    dom::setText(cell->GetChild(RowDate), when);
    dom::setText(cell->GetChild(RowLength), length);
    dom::setText(cell->GetChild(RowSize), bytesShort(clip.sizeBytes));
  }
  showConfirmation(cell, confirming == clip.id, deleting == clip.id);
}

} // namespace shard::ui::app
