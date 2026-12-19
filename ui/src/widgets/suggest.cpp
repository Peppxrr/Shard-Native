#include "widgets/suggest.h"

#include "widgets/dom.h"

#include <algorithm>
#include <cctype>

namespace shard::ui {

namespace {

constexpr int kPage = 8; // rows for Page Up and Page Down

std::string lower(std::string text)
{
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

} // namespace

std::vector<size_t> matching(const std::vector<Suggestion>& items, const std::string& text)
{
  const std::string wanted = lower(dom::trimmed(text));
  std::vector<size_t> found[3]; // starts with it, has it, has it in the detail
  for (size_t i = 0; i < items.size(); ++i) {
    const size_t at = lower(items[i].value).find(wanted);
    if (at == 0)
      found[0].push_back(i);
    else if (at != std::string::npos)
      found[1].push_back(i);
    else if (lower(items[i].detail).find(wanted) != std::string::npos)
      found[2].push_back(i);
  }
  for (const auto& more : {found[1], found[2]})
    found[0].insert(found[0].end(), more.begin(), more.end());
  return found[0];
}

void Suggestions::open(SuggestOptions options)
{
  close();
  options_ = std::move(options);
  field_ = options_.field;
  PopoverOptions popover;
  popover.anchor = options_.anchor ? options_.anchor : options_.field;
  popover.matchWidth = true;
  popover.component = "select-menu";
  popover.classes = "menu suggest";
  Overlays& overlays = Overlays::get();
  id_ = overlays.openPopover(std::move(popover), nullptr);
  if (!id_)
    return;
  Overlays::Layer& layer = *overlays.top();
  panel_ = layer.panel;
  list_ = dom::add(layer.panel, "div", "suggest__list");
  list_->SetAttribute("role", "listbox");
  if (!options_.label.empty())
    list_->SetAttribute("aria-label", options_.label);
  layer.key = [this](const Rml::Event& event) { return key(event); };

  listeners_.add(layer.panel, "mousemove", [this](Rml::Event& event) { mark(rowAt(event.GetTargetElement()), false); });
  // The press took the focus from the field.
  listeners_.add(layer.panel, "mousedown", [this](Rml::Event&) {
    if (field_)
      field_->Focus();
  });
  listeners_.add(layer.panel, "mouseup", [this](Rml::Event& event) {
    if (event.GetParameter<int>("button", 0) == 0)
      choose(rowAt(event.GetTargetElement()));
  });
  build();
}

void Suggestions::close()
{
  const bool open = isOpen();
  listeners_.clear();
  rows_.clear();
  items_.clear();
  typed_.clear();
  message_.clear();
  marked_ = -1;
  list_ = nullptr;
  if (const LayerId id = std::exchange(id_, 0); open)
    Overlays::get().close(id);
}

bool Suggestions::isOpen() const { return id_ && panel_ && Overlays::get().isOpen(id_); }

bool Suggestions::holdsPointer() const
{
  return isOpen() && (panel_->IsPseudoClassSet("hover") || (options_.anchor && options_.anchor->IsPseudoClassSet("hover")));
}

void Suggestions::setItems(std::vector<Suggestion> items)
{
  items_ = std::move(items);
  build();
}

void Suggestions::setMessage(std::string message)
{
  message_ = std::move(message);
  build();
}

void Suggestions::filter(const std::string& typed)
{
  typed_ = typed;
  build();
}

void Suggestions::build()
{
  if (!isOpen())
    return;
  const std::string before = marked_ >= 0 ? rows_[static_cast<size_t>(marked_)].value : "";
  marked_ = -1;
  rows_.clear();
  while (list_->GetNumChildren() > 0)
    list_->RemoveChild(list_->GetLastChild());

  const bool searching = !dom::trimmed(typed_).empty();
  const auto add = [&](const std::string& value, const std::string& label, const Suggestion* item) {
    Rml::Element* row = dom::add(list_, "div", "menu__item");
    row->SetAttribute("role", "option");
    if (item && !item->picture.empty())
      dom::add(row, "shard-image")->SetAttribute("src", item->picture);
    else
      dom::add(row, "shard-icon")->SetAttribute("name", item ? item->icon : "plus");
    dom::setText(dom::add(row, "span", "suggest__value"), label);
    if (item && !item->detail.empty())
      dom::setText(dom::add(row, "span", "suggest__detail"), item->detail);
    rows_.push_back({row, value});
  };
  for (const size_t i : matching(items_, typed_))
    add(items_[i].value, items_[i].value, &items_[i]);
  if (searching && options_.valueOf) {
    const std::string value = options_.valueOf(typed_);
    const bool listed = std::any_of(rows_.begin(), rows_.end(), [&](const Row& row) { return row.value == value; });
    if (!value.empty() && !listed)
      add(value, "Use " + value, nullptr);
  }
  if (rows_.empty() && !message_.empty())
    dom::setText(dom::add(list_, "div", "suggest__message"), message_);

  // While typing the best match is marked, before that what the field has.
  const std::string wanted = searching ? "" : before.empty() ? options_.current : before;
  const auto row = std::find_if(rows_.begin(), rows_.end(), [&](const Row& r) { return r.value == wanted; });
  if (row != rows_.end())
    mark(static_cast<int>(row - rows_.begin()), false);
  else if (searching && !rows_.empty())
    mark(0, false);
  // Its position is known after the next layout.
  list_->SetScrollTop(0);
  if (marked_ > 0)
    runtime::post([row = ElementRef(rows_[static_cast<size_t>(marked_)].element)] {
      if (row)
        row->ScrollIntoView(Rml::ScrollAlignment::Nearest);
    });
  Overlays::get().runtime().requestFrame();
}

void Suggestions::mark(int row, bool scroll)
{
  if (row == marked_)
    return;
  if (marked_ >= 0)
    dom::flag(rows_[static_cast<size_t>(marked_)].element, "data-active", false);
  marked_ = row;
  if (marked_ < 0)
    return;
  Rml::Element* element = rows_[static_cast<size_t>(marked_)].element;
  dom::flag(element, "data-active", true);
  if (scroll)
    element->ScrollIntoView(Rml::ScrollAlignment::Nearest);
}

bool Suggestions::key(const Rml::Event& event)
{
  using namespace Rml::Input;
  const KeyChord chord = chordOf(event);
  const int count = static_cast<int>(rows_.size());
  const auto go = [&](int row) {
    if (count > 0)
      mark(std::clamp(row, 0, count - 1), true);
    return true;
  };
  if (chord.modifiers & (KM_CTRL | KM_ALT | KM_META))
    return false;
  switch (chord.key) {
  case KI_DOWN: return go(marked_ + 1 < count ? marked_ + 1 : 0);
  case KI_UP: return go(marked_ > 0 ? marked_ - 1 : count - 1);
  case KI_NEXT: return go(marked_ + kPage);
  case KI_PRIOR: return go(marked_ - kPage);
  case KI_ESCAPE: close(); return true;
  case KI_TAB: close(); return false; // goes on to the next field
  case KI_RETURN:
  case KI_NUMPADENTER:
    if (marked_ < 0)
      close(); // the field stays as it is
    else
      choose(marked_);
    return true;
  default: return false;
  }
}

void Suggestions::choose(int row)
{
  if (row < 0 || row >= static_cast<int>(rows_.size()))
    return;
  const std::string value = rows_[static_cast<size_t>(row)].value;
  const auto chosen = options_.chosen;
  close();
  if (chosen)
    chosen(value);
}

int Suggestions::rowAt(Rml::Element* element) const
{
  for (; element; element = element->GetParentNode())
    for (size_t i = 0; i < rows_.size(); ++i)
      if (rows_[i].element == element)
        return static_cast<int>(i);
  return -1;
}

} // namespace shard::ui
