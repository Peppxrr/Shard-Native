// A scrolling grid or list of many items, of which only the visible ones exist
// as elements.
//
//   <shard-grid id="clips" mode="grid" ratio="0.5625" caption="48"/>
//
// The items come from C++ through a GridSource. Items are grouped in sections,
// each with a heading that stays at the top while its items scroll by (the
// library's days). The column count follows the width: about 250dp per column
// up to a 1600dp wide grid, growing to 320dp at 3200dp.
//
// Attributes: mode = grid | list, ratio (thumbnail height / width), caption
// (dp below the thumbnail), row (list row height, dp), gap (dp), heading (dp).
// Cells are .grid__cell with aria-selected and data-active, headings are
// .grid__heading. Events on the element: `change` when the selection changed
// (parameters count, active) and `activate` for Enter or a double click
// (parameter index). Buttons, fields and parts with the attribute
// data-dblclick keep their double clicks to themselves.
//
// Keys: arrows, Home, End, Page Up and Down move; Shift extends the selection,
// Ctrl moves without selecting, Ctrl+Space toggles, Ctrl+A selects everything.
#pragma once

#include "runtime/element_ref.h"
#include "runtime/listeners.h"
#include "widgets/control.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace shard::ui {

struct GridSection {
  std::string heading; // empty: no heading row
  size_t count = 0;
  std::string note = {}; // after the heading, quieter: a count
};

class GridSource {
public:
  virtual ~GridSource() = default;
  virtual size_t size() const = 0;
  // Sections in order; their counts add up to size(). One section without a
  // heading by default.
  virtual std::vector<GridSection> sections() const { return {{{}, size()}}; }
  // A new cell element: build the parts all items need.
  virtual void create(Rml::Element* cell) { (void)cell; }
  // Show item `index` in a cell. Cells are reused for other items, so set
  // everything that differs between items.
  virtual void fill(Rml::Element* cell, size_t index) = 0;
};

// An item and how far below the top of the visible part it is, in pixels.
struct GridPlace {
  size_t index = 0;
  float offset = 0;
};

// The ideal column width in dp for a grid that wide.
float idealColumnWidth(float widthDp);
int gridColumns(float widthDp, float idealDp = 0);

struct GridMetrics {
  int columns = 1;
  float cellWidth = 0, cellHeight = 0;
  float gapX = 0, gapY = 0;
  float headingHeight = 0;
};

// Where everything goes, without any elements. Positions are relative to the
// content box of the grid.
class GridGeometry {
public:
  struct Section {
    size_t first = 0, count = 0;
    bool heading = false;
    float top = 0;     // of the heading, or of the first row without one
    float rowsTop = 0; // of the first row
    size_t rows = 0;
  };

  void build(const std::vector<GridSection>& sections, const GridMetrics& metrics);
  const GridMetrics& metrics() const { return metrics_; }
  const std::vector<Section>& sections() const { return sections_; }
  size_t size() const { return size_; }
  float height() const { return height_; }

  size_t sectionOf(size_t index) const;
  // The cell of an item, x and y of its top left corner.
  float cellX(size_t index) const;
  float cellY(size_t index) const;
  // The items whose rows reach into [top, bottom), in order.
  void visible(float top, float bottom, size_t& first, size_t& end) const;
  // The sections whose heading or rows reach into [top, bottom).
  void visibleSections(float top, float bottom, size_t& first, size_t& end) const;
  // The item `rows` rows up (negative) or down, in about the same column.
  size_t moveRows(size_t index, int rows) const;
  // The item at a point, or size() if there is none.
  size_t itemAt(float x, float y) const;

private:
  float pitch() const { return metrics_.cellHeight + metrics_.gapY; }

  GridMetrics metrics_;
  std::vector<Section> sections_;
  size_t size_ = 0;
  float height_ = 0;
};

class GridElement final : public Control {
public:
  explicit GridElement(const Rml::String& tag);
  ~GridElement() override;

  static GridElement* from(Rml::Element* element) { return dynamic_cast<GridElement*>(element); }

  // The source has to outlive the grid or be replaced first.
  void setSource(GridSource* source);
  // The items changed. The selection is cleared when the count changes. The
  // grid stays scrolled as it is, or so that the item in `keep` is where it
  // was: take placeOnScreen() before the change.
  void refresh(std::optional<GridPlace> keep = {});
  // The active item, or the first one on screen when that is out of sight.
  std::optional<GridPlace> placeOnScreen();
  // One item changed, or what all of them show.
  void refill(size_t index);
  void refill();
  // The item an element in a cell belongs to, or size() if there is none.
  size_t indexOf(Rml::Element* element) const;

  std::vector<size_t> selection() const;
  size_t selectedCount() const { return selectedCount_; }
  bool isSelected(size_t index) const { return index < selected_.size() && selected_[index]; }
  void select(const std::vector<size_t>& indices);
  // The item with the keyboard cursor, or size() if there is none.
  size_t active() const { return active_; }
  void setActive(size_t index, bool scroll = true);
  void scrollToItem(size_t index);

  bool wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const override;
  bool pressable() const override { return false; }
  const GridGeometry& geometry() const { return geometry_; }
  // Elements in use for items right now, for tests and measurements.
  size_t cellCount() const { return cells_.size(); }

protected:
  void build() override;
  void sync() override;
  void OnAttributeChange(const Rml::ElementAttributes& changed) override;

private:
  struct Cell {
    ElementRef element;
    size_t index = 0;
  };

  bool layout();
  bool measure();
  void place();
  Rml::Element* takeCell(std::vector<Cell>& spare);
  void showSelection(const Cell& cell) const;
  void showSelectionAll();
  void pressed(Rml::Event& event);
  void keyDown(Rml::Event& event);
  void moveTo(size_t index, bool extend, bool keepSelection);
  void selectRange(size_t from, size_t to, bool add);
  void changed();

  GridSource* source_ = nullptr;
  GridGeometry geometry_;
  std::vector<GridSection> sections_;
  std::vector<std::pair<std::string, std::string>> headingText_; // heading and note per section of the geometry
  std::vector<Cell> cells_;
  std::vector<ElementRef> headings_; // one per visible section, the first stays at the top
  std::vector<size_t> headingSections_;
  ElementRef space_;
  std::shared_ptr<void> layoutHook_;
  Listeners listeners_;
  std::vector<bool> selected_;
  size_t selectedCount_ = 0;
  size_t active_ = 0, anchor_ = 0;
  float width_ = -1, scale_ = 0;
  float shownTop_ = -1, shownBottom_ = -1;
  std::optional<GridPlace> keep_; // for the next layout
  size_t reveal_ = SIZE_MAX;
  bool stale_ = true;
};

} // namespace shard::ui
