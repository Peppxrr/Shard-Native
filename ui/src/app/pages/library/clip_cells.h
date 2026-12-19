// Fills the cells of the library's grid: cards, or rows in the list view. What
// a click on a part of a cell means is in its data-action, for the page.
#pragma once

#include "app/pages/library/clip_list.h"
#include "app/pages/library/name_field.h"
#include "widgets/grid.h"

#include <map>
#include <string>

namespace shard::ui::app {

class ClipCells final : public GridSource {
public:
  explicit ClipCells(const ClipList& list) : list_(list) {}

  bool rows = false;                         // list view
  std::string confirming;                    // the clip that asks whether to delete it
  std::string deleting;                      // and the one on its way out
  NameEdit name;                             // the name being typed, here or in the viewer
  std::map<std::string, std::string> errors; // by clip id

  size_t size() const override { return list_.size(); }
  std::vector<GridSection> sections() const override;
  void create(Rml::Element* cell) override;
  void fill(Rml::Element* cell, size_t index) override;

private:
  const ClipList& list_;
};

} // namespace shard::ui::app
