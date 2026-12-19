#include "widgets/grid.h"

#include "runtime/shortcuts.h"
#include "widgets/overlays.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace shard::ui {

namespace {

float number(const Rml::Element* element, const char* name, float fallback)
{
  const auto text = element->GetAttribute<Rml::String>(name, "");
  if (text.empty())
    return fallback;
  char* end = nullptr;
  const float value = std::strtof(text.c_str(), &end);
  return end != text.c_str() && std::isfinite(value) && value >= 0 ? value : fallback;
}

bool interactive(const Rml::Element* element)
{
  return element->GetTagName() == "button" || element->GetTagName() == "input" || element->GetTagName() == "select" ||
         element->GetTagName() == "textarea";
}

} // namespace

float idealColumnWidth(float widthDp)
{
  if (widthDp <= 1600)
    return 250;
  if (widthDp >= 3200)
    return 320;
  return 250 + (widthDp - 1600) / 1600 * 70;
}

int gridColumns(float widthDp, float idealDp)
{
  if (!(widthDp > 0))
    return 1;
  const float ideal = idealDp > 0 ? idealDp : idealColumnWidth(widthDp);
  return std::max(1, static_cast<int>(std::lround(widthDp / ideal)));
}

// --- geometry ----------------------------------------------------------------

void GridGeometry::build(const std::vector<GridSection>& sections, const GridMetrics& metrics)
{
  metrics_ = metrics;
  metrics_.columns = std::max(1, metrics_.columns);
  sections_.clear();
  size_ = 0;
  const auto columns = static_cast<size_t>(metrics_.columns);
  float y = 0;
  for (const GridSection& in : sections) {
    if (in.count == 0)
      continue;
    Section section;
    section.first = size_;
    section.count = in.count;
    section.heading = !in.heading.empty();
    section.top = y;
    if (section.heading)
      y += metrics_.headingHeight;
    section.rowsTop = y;
    section.rows = (in.count + columns - 1) / columns;
    y += static_cast<float>(section.rows) * pitch();
    sections_.push_back(section);
    size_ += in.count;
  }
  height_ = std::max(0.f, y - (sections_.empty() ? 0 : metrics_.gapY));
}

size_t GridGeometry::sectionOf(size_t index) const
{
  const auto it = std::upper_bound(sections_.begin(), sections_.end(), index, [](size_t i, const Section& s) { return i < s.first; });
  return it == sections_.begin() ? 0 : static_cast<size_t>(it - sections_.begin()) - 1;
}

float GridGeometry::cellX(size_t index) const
{
  if (sections_.empty())
    return 0;
  const Section& s = sections_[sectionOf(index)];
  const size_t column = (index - s.first) % static_cast<size_t>(metrics_.columns);
  return static_cast<float>(column) * (metrics_.cellWidth + metrics_.gapX);
}

float GridGeometry::cellY(size_t index) const
{
  if (sections_.empty())
    return 0;
  const Section& s = sections_[sectionOf(index)];
  const size_t row = (index - s.first) / static_cast<size_t>(metrics_.columns);
  return s.rowsTop + static_cast<float>(row) * pitch();
}

void GridGeometry::visibleSections(float top, float bottom, size_t& first, size_t& end) const
{
  const auto ends = [this](const Section& s) { return s.rowsTop + static_cast<float>(s.rows) * pitch(); };
  const auto from = std::partition_point(sections_.begin(), sections_.end(), [&](const Section& s) { return ends(s) <= top; });
  const auto to = std::partition_point(from, sections_.end(), [&](const Section& s) { return s.top < bottom; });
  first = static_cast<size_t>(from - sections_.begin());
  end = static_cast<size_t>(to - sections_.begin());
}

void GridGeometry::visible(float top, float bottom, size_t& first, size_t& end) const
{
  size_t from = 0, to = 0;
  visibleSections(top, bottom, from, to);
  first = end = size_;
  if (from >= to)
    return;
  const auto columns = static_cast<size_t>(metrics_.columns);
  const Section& a = sections_[from];
  const float row = std::floor((top - a.rowsTop) / pitch());
  first = a.first + std::min(a.count, static_cast<size_t>(std::max(0.f, row)) * columns);
  const Section& b = sections_[to - 1];
  const float rows = std::ceil((bottom - b.rowsTop) / pitch());
  end = b.first + std::min(b.count, static_cast<size_t>(std::max(0.f, rows)) * columns);
  end = std::max(first, end);
}

size_t GridGeometry::moveRows(size_t index, int rows) const
{
  if (sections_.empty())
    return index;
  const auto columns = static_cast<size_t>(metrics_.columns);
  size_t s = sectionOf(index);
  const size_t local = index - sections_[s].first;
  const size_t column = local % columns;
  long long row = static_cast<long long>(local / columns) + rows;
  while (row < 0 && s > 0)
    row += static_cast<long long>(sections_[--s].rows);
  while (row >= static_cast<long long>(sections_[s].rows) && s + 1 < sections_.size())
    row -= static_cast<long long>(sections_[s++].rows);
  const Section& to = sections_[s];
  row = std::clamp<long long>(row, 0, static_cast<long long>(to.rows) - 1);
  const size_t start = static_cast<size_t>(row) * columns;
  return to.first + start + std::min(column, to.count - start - 1);
}

size_t GridGeometry::itemAt(float x, float y) const
{
  size_t from = 0, to = 0;
  visibleSections(y, y + 0.5f, from, to);
  if (from >= to || x < 0)
    return size_;
  const Section& s = sections_[from];
  if (y < s.rowsTop)
    return size_; // the heading
  const auto row = static_cast<size_t>((y - s.rowsTop) / pitch());
  const auto column = static_cast<size_t>(x / (metrics_.cellWidth + metrics_.gapX));
  if (y - s.rowsTop - static_cast<float>(row) * pitch() >= metrics_.cellHeight ||
      x - static_cast<float>(column) * (metrics_.cellWidth + metrics_.gapX) >= metrics_.cellWidth || column >= static_cast<size_t>(metrics_.columns))
    return size_; // a gap
  const size_t local = row * static_cast<size_t>(metrics_.columns) + column;
  return local < s.count ? s.first + local : size_;
}

// --- element -----------------------------------------------------------------

GridElement::GridElement(const Rml::String& tag) : Control(tag)
{
  SetAttribute("data-shard-component", "grid");
  SetAttribute("role", "listbox");
  SetAttribute("aria-multiselectable", "true");
}

GridElement::~GridElement() = default;

void GridElement::build()
{
  space_ = dom::add(this, "div", "grid__space");
  // Each frame after the layout: the width is known then, and so is the
  // scroll position.
  layoutHook_ = Overlays::get().runtime().onLayout([this] { return layout(); });
  listeners_.add(this, "scroll", [this](Rml::Event&) { place(); });
  listeners_.add(this, "mousedown", [this](Rml::Event& event) { pressed(event); });
  listeners_.add(this, "dblclick", [this](Rml::Event& event) {
    for (Rml::Element* e = event.GetTargetElement(); e && e != this; e = e->GetParentNode())
      if (interactive(e) || e->HasAttribute("data-dblclick"))
        return;
    const size_t index = indexOf(event.GetTargetElement());
    if (index < geometry_.size()) {
      Rml::Dictionary parameters;
      parameters["index"] = static_cast<int>(index);
      DispatchEvent("activate", parameters);
    }
  });
  listeners_.add(this, "keydown", [this](Rml::Event& event) { keyDown(event); });
}

void GridElement::sync() {}

void GridElement::OnAttributeChange(const Rml::ElementAttributes& changed)
{
  Control::OnAttributeChange(changed);
  for (const char* name : {"mode", "ratio", "caption", "row", "gap", "heading", "ideal"})
    if (changed.find(name) != changed.end())
      stale_ = true;
  if (changed.find("mode") != changed.end())
    SetClass("grid--list", GetAttribute<Rml::String>("mode", "") == "list");
}

void GridElement::setSource(GridSource* source)
{
  source_ = source;
  refresh();
}

void GridElement::refresh(std::optional<GridPlace> keep)
{
  sections_ = source_ ? source_->sections() : std::vector<GridSection>{};
  headingText_.clear();
  for (const GridSection& section : sections_)
    if (section.count > 0)
      headingText_.emplace_back(section.heading, section.note);
  const size_t size = source_ ? source_->size() : 0;
  if (size != selected_.size()) {
    selected_.assign(size, false);
    selectedCount_ = 0;
    active_ = anchor_ = size;
  }
  // Every cell shows something else now.
  for (Cell& cell : cells_)
    if (Rml::Element* element = cell.element.get())
      RemoveChild(element);
  cells_.clear();
  // Where the old items were says nothing about the new ones.
  geometry_ = {};
  keep_ = keep;
  stale_ = true;
  Overlays::get().runtime().requestFrame();
}

void GridElement::refill(size_t index)
{
  for (const Cell& cell : cells_)
    if (cell.index == index && cell.element && source_)
      source_->fill(cell.element.get(), index);
}

void GridElement::refill()
{
  for (const Cell& cell : cells_)
    if (cell.element && source_ && cell.index < source_->size())
      source_->fill(cell.element.get(), cell.index);
}

std::optional<GridPlace> GridElement::placeOnScreen()
{
  if (geometry_.size() == 0)
    return std::nullopt;
  const float padTop = GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Top);
  const float top = GetScrollTop() - padTop, bottom = top + GetClientHeight();
  const auto offset = [&](size_t index) { return geometry_.cellY(index) - top; };
  if (active_ < geometry_.size() && geometry_.cellY(active_) < bottom && geometry_.cellY(active_) + geometry_.metrics().cellHeight > top)
    return GridPlace{active_, offset(active_)};
  if (top <= 0)
    return std::nullopt; // at the top, which is where it should stay
  size_t first = 0, end = 0;
  geometry_.visible(top, bottom, first, end);
  return first < end ? std::optional(GridPlace{first, offset(first)}) : std::nullopt;
}

bool GridElement::layout()
{
  if (!source_ || !space_ || !IsVisible(true))
    return false;
  // How far the grid can scroll is only known after the next layout.
  if (measure())
    return true;
  if (const auto keep = std::exchange(keep_, std::nullopt); keep && keep->index < geometry_.size()) {
    SetScrollTop(geometry_.cellY(keep->index) + GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Top) - keep->offset);
    if (keep->index == active_)
      scrollToItem(active_); // all of it
  }
  if (const size_t index = std::exchange(reveal_, SIZE_MAX); index < geometry_.size())
    scrollToItem(index);
  place();
  return IsLayoutDirty();
}

bool GridElement::measure()
{
  const float scale = Overlays::get().runtime().scale();
  const Rml::Box& box = GetBox();
  const float width = GetClientWidth() - box.GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Left) - box.GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Right);
  if (!stale_ && width == width_ && scale == scale_)
    return false;
  if (width <= 0)
    return false;
  // Another width or look: what the user is looking at stays where it is.
  if (!keep_)
    keep_ = placeOnScreen();
  stale_ = false;
  width_ = width;
  scale_ = scale;

  const bool list = GetAttribute<Rml::String>("mode", "") == "list";
  GridMetrics metrics;
  const float gap = std::round(number(this, "gap", list ? 0.f : 16.f) * scale);
  metrics.columns = list ? 1 : gridColumns(width / scale, number(this, "ideal", 0.f));
  metrics.gapX = gap;
  metrics.gapY = list ? 0 : gap;
  // Whole pixels keep borders and text sharp; the last column may end a
  // pixel or two early.
  metrics.cellWidth = std::floor((width - gap * static_cast<float>(metrics.columns - 1)) / static_cast<float>(metrics.columns));
  metrics.cellHeight = list ? std::round(number(this, "row", 48.f) * scale)
                            : std::round(metrics.cellWidth * number(this, "ratio", 0.5625f) + number(this, "caption", 48.f) * scale);
  metrics.headingHeight = std::round(number(this, "heading", 40.f) * scale);
  geometry_.build(sections_, metrics);

  dom::setPixels(space_.get(), Rml::PropertyId::Height, geometry_.height());
  for (const Cell& cell : cells_)
    if (Rml::Element* element = cell.element.get()) {
      dom::setPixels(element, Rml::PropertyId::Width, metrics.cellWidth);
      dom::setPixels(element, Rml::PropertyId::Height, metrics.cellHeight);
    }
  for (const ElementRef& heading : headings_)
    if (heading)
      dom::setPixels(heading.get(), Rml::PropertyId::Height, metrics.headingHeight);
  shownTop_ = shownBottom_ = -1;
  return true;
}

Rml::Element* GridElement::takeCell(std::vector<Cell>& spare)
{
  while (!spare.empty()) {
    Rml::Element* element = spare.back().element.get();
    spare.pop_back();
    if (element)
      return element;
  }
  Rml::Element* element = dom::add(this, "div", "grid__cell");
  element->SetAttribute("role", "option");
  dom::setPixels(element, Rml::PropertyId::Width, geometry_.metrics().cellWidth);
  dom::setPixels(element, Rml::PropertyId::Height, geometry_.metrics().cellHeight);
  source_->create(element);
  return element;
}

void GridElement::place()
{
  if (!source_ || !space_ || stale_ || width_ <= 0)
    return;
  const Rml::Box& box = GetBox();
  const float padLeft = box.GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Left);
  const float padTop = box.GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Top);
  const float view = GetClientHeight();
  const float top = GetScrollTop() - padTop, bottom = top + view;

  if (top < shownTop_ || bottom > shownBottom_) {
    // Half a screen more on both sides, so that most scrolling only moves
    // what is there already.
    shownTop_ = top - view / 2;
    shownBottom_ = bottom + view / 2;
    size_t first = 0, end = 0;
    geometry_.visible(shownTop_, shownBottom_, first, end);

    std::vector<Cell> kept, spare;
    for (Cell& cell : cells_)
      (cell.index >= first && cell.index < end && cell.element ? kept : spare).push_back(std::move(cell));
    std::sort(kept.begin(), kept.end(), [](const Cell& a, const Cell& b) { return a.index < b.index; });
    cells_.clear();
    size_t k = 0;
    for (size_t index = first; index < end; ++index) {
      if (k < kept.size() && kept[k].index == index) {
        cells_.push_back(std::move(kept[k++]));
        continue;
      }
      Rml::Element* element = takeCell(spare);
      source_->fill(element, index);
      cells_.push_back({ElementRef(element), index});
      showSelection(cells_.back());
    }
    for (Cell& cell : spare)
      if (Rml::Element* element = cell.element.get())
        RemoveChild(element);
    for (const Cell& cell : cells_) {
      dom::setPixels(cell.element.get(), Rml::PropertyId::Left, padLeft + geometry_.cellX(cell.index));
      dom::setPixels(cell.element.get(), Rml::PropertyId::Top, padTop + geometry_.cellY(cell.index));
    }

    size_t from = 0, to = 0;
    geometry_.visibleSections(shownTop_, shownBottom_, from, to);
    std::vector<size_t> wanted;
    for (size_t s = from; s < to; ++s)
      if (geometry_.sections()[s].heading)
        wanted.push_back(s);
    while (headings_.size() < wanted.size()) {
      Rml::Element* heading = dom::add(this, "div", "grid__heading");
      dom::add(heading, "span");
      dom::add(heading, "span", "grid__note");
      dom::setPixels(heading, Rml::PropertyId::Height, geometry_.metrics().headingHeight);
      headings_.emplace_back(heading);
    }
    while (headings_.size() > wanted.size()) {
      if (Rml::Element* heading = headings_.back().get())
        RemoveChild(heading);
      headings_.pop_back();
    }
    headingSections_ = wanted;
    for (size_t i = 0; i < wanted.size(); ++i) {
      Rml::Element* heading = headings_[i].get();
      const auto& section = geometry_.sections()[wanted[i]];
      dom::setText(heading->GetChild(0), headingText_[wanted[i]].first);
      dom::setText(heading->GetChild(1), headingText_[wanted[i]].second);
      dom::setPixels(heading, Rml::PropertyId::Left, padLeft);
      dom::setPixels(heading, Rml::PropertyId::Top, padTop + section.top);
      dom::setPixels(heading, Rml::PropertyId::Width, width_);
    }
  }

  // The heading of the section at the top stays there until the next one
  // pushes it away.
  for (size_t i = 0; i < headingSections_.size(); ++i) {
    const auto& section = geometry_.sections()[headingSections_[i]];
    const float end = section.rowsTop + static_cast<float>(section.rows) * (geometry_.metrics().cellHeight + geometry_.metrics().gapY);
    const float y = std::max(section.top, std::min(top, end - geometry_.metrics().headingHeight));
    if (Rml::Element* heading = headings_[i].get()) {
      dom::setPixels(heading, Rml::PropertyId::Top, padTop + y);
      // Only the one at the top; those above are out of sight anyway.
      dom::flag(heading, "data-stuck", top > section.top && top < end);
    }
  }
}

void GridElement::showSelection(const Cell& cell) const
{
  if (Rml::Element* element = cell.element.get()) {
    dom::attribute(element, "aria-selected", isSelected(cell.index) ? "true" : "false");
    dom::flag(element, "data-active", cell.index == active_);
  }
}

void GridElement::showSelectionAll()
{
  for (const Cell& cell : cells_)
    showSelection(cell);
}

std::vector<size_t> GridElement::selection() const
{
  std::vector<size_t> out;
  out.reserve(selectedCount_);
  for (size_t i = 0; i < selected_.size() && out.size() < selectedCount_; ++i)
    if (selected_[i])
      out.push_back(i);
  return out;
}

void GridElement::select(const std::vector<size_t>& indices)
{
  std::fill(selected_.begin(), selected_.end(), false);
  selectedCount_ = 0;
  for (const size_t index : indices)
    if (index < selected_.size() && !selected_[index]) {
      selected_[index] = true;
      ++selectedCount_;
    }
  showSelectionAll();
}

void GridElement::setActive(size_t index, bool scroll)
{
  if (index >= selected_.size())
    return;
  active_ = anchor_ = index;
  showSelectionAll();
  if (scroll)
    scrollToItem(index);
}

void GridElement::scrollToItem(size_t index)
{
  if (stale_) {
    reveal_ = index;
    return;
  }
  if (index >= geometry_.size())
    return;
  const Rml::Box& box = GetBox();
  const float padTop = box.GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Top);
  const size_t s = geometry_.sectionOf(index);
  const auto& section = geometry_.sections()[s];
  // Not behind the heading that stays at the top. In the first row the
  // heading itself comes into view, and above the first one the padding.
  const bool firstRow = index - section.first < static_cast<size_t>(geometry_.metrics().columns);
  const float covered = section.heading ? geometry_.metrics().headingHeight : 0;
  const float y = padTop + geometry_.cellY(index);
  const float view = GetClientHeight();
  const float scroll = GetScrollTop();
  if (y - covered < scroll)
    SetScrollTop(firstRow ? (s == 0 ? 0.f : padTop + section.top) : y - covered - geometry_.metrics().gapY);
  else if (y + geometry_.metrics().cellHeight > scroll + view)
    SetScrollTop(y + geometry_.metrics().cellHeight + geometry_.metrics().gapY - view);
  place();
}

size_t GridElement::indexOf(Rml::Element* element) const
{
  for (; element && element != this; element = element->GetParentNode())
    if (element->IsClassSet("grid__cell"))
      for (const Cell& cell : cells_)
        if (cell.element.get() == element)
          return cell.index;
  return geometry_.size();
}

void GridElement::pressed(Rml::Event& event)
{
  for (Rml::Element* e = event.GetTargetElement(); e && e != this; e = e->GetParentNode())
    if (interactive(e))
      return; // a button in a cell handles its own clicks
  const int button = event.GetParameter<int>("button", 0);
  const bool ctrl = event.GetParameter<int>("ctrl_key", 0) != 0 || event.GetParameter<int>("meta_key", 0) != 0;
  const bool shift = event.GetParameter<int>("shift_key", 0) != 0;
  const size_t index = indexOf(event.GetTargetElement());
  if (index >= geometry_.size()) {
    if (button == 0 && !ctrl && !shift && selectedCount_ > 0) {
      select({});
      changed();
    }
    return;
  }
  if (button == 1) {
    // A right click keeps the selection it lands in.
    if (!isSelected(index))
      select({index});
    active_ = anchor_ = index;
  } else if (button != 0) {
    return;
  } else if (shift) {
    active_ = index;
    selectRange(anchor_ < selected_.size() ? anchor_ : index, index, ctrl);
  } else if (ctrl) {
    selected_[index] = !selected_[index];
    selectedCount_ += selected_[index] ? 1 : static_cast<size_t>(-1);
    active_ = anchor_ = index;
  } else {
    select({index});
    active_ = anchor_ = index;
  }
  changed();
}

bool GridElement::wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const
{
  using namespace Rml::Input;
  switch (key) {
  case KI_LEFT:
  case KI_RIGHT:
  case KI_UP:
  case KI_DOWN:
  case KI_HOME:
  case KI_END:
  case KI_PRIOR:
  case KI_NEXT:
  case KI_RETURN:
  case KI_NUMPADENTER: return (modifiers & (KM_ALT | KM_META)) == 0;
  case KI_SPACE: return modifiers == KM_CTRL;
  case KI_A: return modifiers == KM_CTRL;
  case KI_ESCAPE: return modifiers == 0 && selectedCount_ > 1; // a single one is just where the user is
  default: return false;
  }
}

void GridElement::keyDown(Rml::Event& event)
{
  using namespace Rml::Input;
  if (event.GetTargetElement() != this || geometry_.size() == 0)
    return;
  const KeyChord chord = chordOf(event);
  if (!wantsKey(chord.key, chord.modifiers))
    return;
  const bool shift = (chord.modifiers & KM_SHIFT) != 0, ctrl = (chord.modifiers & KM_CTRL) != 0;
  const size_t last = geometry_.size() - 1;
  size_t current = active_;
  if (current > last) {
    size_t first = 0, end = 0;
    const float top = GetScrollTop() - GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Top);
    geometry_.visible(top, top + GetClientHeight(), first, end);
    current = std::min(first, last);
  }
  const float pitch = geometry_.metrics().cellHeight + geometry_.metrics().gapY;
  const int page = std::max(1, static_cast<int>(GetClientHeight() / std::max(1.f, pitch)) - 1);
  size_t next = current;
  switch (chord.key) {
  case KI_LEFT: next = active_ > last ? current : current - (current > 0 ? 1 : 0); break;
  case KI_RIGHT: next = active_ > last ? current : std::min(current + 1, last); break;
  case KI_UP: next = active_ > last ? current : geometry_.moveRows(current, -1); break;
  case KI_DOWN: next = active_ > last ? current : geometry_.moveRows(current, 1); break;
  case KI_PRIOR: next = geometry_.moveRows(current, -page); break;
  case KI_NEXT: next = geometry_.moveRows(current, page); break;
  case KI_HOME: next = 0; break;
  case KI_END: next = last; break;
  case KI_SPACE:
    active_ = current;
    selected_[current] = !selected_[current];
    selectedCount_ += selected_[current] ? 1 : static_cast<size_t>(-1);
    changed();
    event.StopPropagation();
    return;
  case KI_A:
    std::fill(selected_.begin(), selected_.end(), true);
    selectedCount_ = selected_.size();
    changed();
    event.StopPropagation();
    return;
  case KI_ESCAPE:
    select({});
    changed();
    event.StopPropagation();
    return;
  case KI_RETURN:
  case KI_NUMPADENTER: {
    Rml::Dictionary parameters;
    parameters["index"] = static_cast<int>(current);
    DispatchEvent("activate", parameters);
    event.StopPropagation();
    return;
  }
  default: return;
  }
  moveTo(next, shift, ctrl);
  event.StopPropagation();
}

void GridElement::moveTo(size_t index, bool extend, bool keepSelection)
{
  active_ = index;
  if (extend)
    selectRange(anchor_ < selected_.size() ? anchor_ : index, index, keepSelection);
  else if (!keepSelection) {
    select({index});
    anchor_ = index;
  }
  scrollToItem(index);
  changed();
}

void GridElement::selectRange(size_t from, size_t to, bool add)
{
  if (!add) {
    std::fill(selected_.begin(), selected_.end(), false);
    selectedCount_ = 0;
  }
  for (size_t i = std::min(from, to); i <= std::max(from, to) && i < selected_.size(); ++i)
    if (!selected_[i]) {
      selected_[i] = true;
      ++selectedCount_;
    }
}

void GridElement::changed()
{
  showSelectionAll();
  Rml::Dictionary parameters;
  parameters["count"] = static_cast<int>(selectedCount_);
  parameters["active"] = static_cast<int>(active_ < geometry_.size() ? active_ : -1);
  DispatchEvent(Rml::EventId::Change, parameters);
}

} // namespace shard::ui
