// Renames a clip where its name stands: the label becomes a text field with
// the whole name selected.
#pragma once

#include <RmlUi/Core/Element.h>

#include <string>

namespace shard::ui::app {

struct NameEdit {
  // The label that became a field: in a card or row of the list, or one of
  // the two in the viewer.
  enum class Place { None, Card, Title, File };
  Place place = Place::None;
  std::string id;         // of the clip
  std::string name, text; // the name so far and as typed, without ".mp4"
  std::string problem;    // why the typed name was not taken
  bool saving = false;

  explicit operator bool() const { return place != Place::None; }
  std::string typed() const; // trimmed
};

// Why a clip cannot have this name, or nothing.
std::string nameProblem(const std::string& name);

// Puts a field for `edit` in place of `label`, or the label back without one.
void showNameField(Rml::Element* label, const NameEdit* edit);

} // namespace shard::ui::app
