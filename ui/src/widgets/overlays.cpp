#include "widgets/overlays.h"

#include <RmlUi/Core/ComputedValues.h>

#include <algorithm>
#include <utility>

namespace shard::ui {

namespace {

std::vector<Overlays*> g_overlays; // one per window
LayerId g_nextId = 1;
constexpr float kMargin = 8; // dp kept free at the window edges

void collect(Rml::Element* element, std::vector<Rml::Element*>& out)
{
  for (int i = 0; i < element->GetNumChildren(); ++i) {
    Rml::Element* child = element->GetChild(i);
    if (!child->IsVisible() || child->HasAttribute("disabled"))
      continue;
    const auto& computed = child->GetComputedValues();
    if (computed.tab_index() == Rml::Style::TabIndex::Auto && computed.focus() != Rml::Style::Focus::None)
      out.push_back(child);
    collect(child, out);
  }
}

// Whether any scroll container between the element and the window hides it.
bool scrolledAway(Rml::Element* element)
{
  const dom::Rect rect = dom::rectOf(element);
  for (Rml::Element* parent = element->GetParentNode(); parent; parent = parent->GetParentNode()) {
    const auto& computed = parent->GetComputedValues();
    if (computed.overflow_x() == Rml::Style::Overflow::Visible && computed.overflow_y() == Rml::Style::Overflow::Visible)
      continue;
    const dom::Rect view = dom::rectOf(parent);
    if (rect.right() <= view.x || rect.x >= view.right() || rect.bottom() <= view.y || rect.y >= view.bottom())
      return true;
  }
  return false;
}

} // namespace

std::vector<Rml::Element*> tabStops(Rml::Element* root)
{
  std::vector<Rml::Element*> stops;
  collect(root, stops);
  return stops;
}

Overlays& Overlays::get()
{
  for (Overlays* overlays : g_overlays)
    if (&overlays->runtime_ == &Runtime::current())
      return *overlays;
  return *g_overlays.front();
}

Overlays::Overlays(Runtime& runtime) : runtime_(runtime)
{
  g_overlays.push_back(this);
  hooks_.push_back(runtime.onLayout([this] { return layout(); }));
  hooks_.push_back(runtime.onKey([this](const Rml::Event& event) { return key(event); }));
  runtime.onShell([this](Rml::ElementDocument& document) { attach(document); });
  runtime.onUnload([this] { return layers_.empty(); }); // a dialog waits for an answer
  runtime.onPointerElsewhere([this] { closePopovers(); });
  runtime.router().onChange([this](const std::string&) { closePopovers(); });

  Rml::Element* root = runtime.context().GetRootElement();
  listeners_.add(root, "mousedown", [this](Rml::Event& event) { pressed(event); }, true);
  listeners_.add(root, "mousemove", [this](Rml::Event&) { keyboard_ = false; }, true);
  // RmlUi has no such event. Sent on release, as Windows programs do.
  listeners_.add(root, "mouseup", [](Rml::Event& event) {
    if (event.GetParameter<int>("button", 0) == 1)
      event.GetTargetElement()->DispatchEvent("contextmenu", event.GetParameters());
  });
  // A reload throws the old document away together with everything open in it.
  listeners_.add(root, "unload", [this](Rml::Event& event) {
    if (!host_ || event.GetTargetElement() != host_->GetOwnerDocument())
      return;
    while (!layers_.empty()) {
      layers_.back()->closed = nullptr;
      remove(layers_.size() - 1);
    }
    flush();
    host_ = nullptr;
  }, true);
}

Overlays::~Overlays()
{
  for (auto& layer : layers_)
    closing_.push_back(std::move(layer));
  layers_.clear();
  flush();
  std::erase(g_overlays, this);
}

void Overlays::attach(Rml::ElementDocument& document)
{
  host_ = dom::add(&document, "div", "overlays");
}

Rml::Element* Overlays::focused() const { return runtime_.context().GetFocusElement(); }

Overlays::Layer& Overlays::push(std::unique_ptr<Layer> layer)
{
  layer->id = g_nextId++;
  layer->returnFocus = focused();
  layers_.push_back(std::move(layer));
  Layer& added = *layers_.back();
  if (added.dialog)
    runtime_.shortcuts().setBoundary(added.root);
  runtime_.requestFrame();
  return added;
}

LayerId Overlays::openPopover(PopoverOptions options, std::unique_ptr<View> view)
{
  if (!host_ || !options.anchor)
    return 0;
  // One popover at a time, except one opened from inside another.
  while (Layer* open = top()) {
    if (open->dialog || dom::contains(open->root, options.anchor))
      break;
    const bool same = open->anchor.get() == options.anchor && !options.point;
    close(open->id);
    if (same)
      return 0;
  }
  auto layer = std::make_unique<Layer>();
  layer->root = layer->panel = dom::add(host_, "div", "popover " + options.classes);
  if (!options.component.empty())
    layer->panel->SetAttribute("data-shard-component", options.component);
  // Drawn only once it is in place.
  layer->panel->SetProperty(Rml::PropertyId::Visibility, Rml::Property(Rml::Style::Visibility::Hidden));
  layer->anchor = options.anchor;
  layer->closed = std::move(options.closed);
  layer->popover = std::move(options);
  if (view)
    view->mount(runtime_, *layer->panel, {});
  layer->view = std::move(view);
  return push(std::move(layer)).id;
}

void Overlays::close(LayerId id)
{
  const auto it = std::find_if(layers_.begin(), layers_.end(), [&](const auto& l) { return l->id == id; });
  if (it != layers_.end())
    remove(static_cast<size_t>(it - layers_.begin()));
}

void Overlays::remove(size_t index)
{
  std::unique_ptr<Layer> layer = std::move(layers_[index]);
  layers_.erase(layers_.begin() + static_cast<ptrdiff_t>(index));

  Rml::Element* dialog = nullptr;
  for (const auto& l : layers_)
    if (l->dialog)
      dialog = l->root;
  runtime_.shortcuts().setBoundary(dialog);

  // Give the focus back, unless the user already put it somewhere else.
  const bool inside = dom::contains(layer->root, focused()) || !dom::contains(runtime_.document(), focused());
  if (Rml::Element* previous = layer->returnFocus.get(); inside && previous && previous->IsVisible(true))
    previous->Focus(keyboard_);
  else if (inside && runtime_.document())
    runtime_.document()->Focus();
  layer->root->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::None));

  const auto closed = std::move(layer->closed);
  closing_.push_back(std::move(layer));
  runtime::post([] {
    for (Overlays* overlays : std::vector(g_overlays))
      overlays->flush();
  });
  if (closed)
    closed();
}

void Overlays::flush()
{
  for (const auto& layer : std::exchange(closing_, {})) {
    if (layer->view)
      layer->view->unmount();
    layer->root->GetParentNode()->RemoveChild(layer->root);
  }
}

bool Overlays::isOpen(LayerId id) const
{
  return std::any_of(layers_.begin(), layers_.end(), [&](const auto& l) { return l->id == id; });
}

void Overlays::closePopovers()
{
  for (size_t i = layers_.size(); i-- > 0;)
    if (i < layers_.size() && !layers_[i]->dialog)
      remove(i);
}

bool Overlays::dialogOpen() const
{
  return std::any_of(layers_.begin(), layers_.end(), [](const auto& l) { return l->dialog; });
}

// --- placement ---------------------------------------------------------------

bool Overlays::place(Layer& layer)
{
  Rml::Element* panel = layer.panel;
  const float dp = runtime_.scale();
  const Rml::Vector2i window = runtime_.context().GetDimensions();
  const PopoverOptions& options = layer.popover;
  const dom::Rect anchor = options.point ? dom::Rect{options.point->x, options.point->y, 0, 0} : dom::rectOf(layer.anchor.get());

  bool changed = false;
  if (options.matchWidth && dom::setPixels(panel, Rml::PropertyId::MinWidth, anchor.width))
    return true; // measure again first
  const Rml::Vector2f size = panel->GetBox().GetSize(Rml::BoxArea::Border);
  // The height it would like, even while it scrolls.
  const float wanted = size.y + std::max(0.f, panel->GetScrollHeight() - panel->GetClientHeight());
  const float limit = options.maxHeight > 0 ? options.maxHeight * dp : wanted;
  const float height = std::min(wanted, limit);
  const Placed placed = ui::place(anchor, size.x, height, static_cast<float>(window.x), static_cast<float>(window.y), options.side, options.align,
                                  options.point ? 0 : options.gap * dp, kMargin * dp);
  changed = dom::setPixels(panel, Rml::PropertyId::MaxHeight, options.maxHeight > 0 ? std::min(limit, placed.maxHeight) : placed.maxHeight) || changed;
  changed = dom::setPixels(panel, Rml::PropertyId::Left, placed.x) || changed;
  changed = dom::setPixels(panel, Rml::PropertyId::Top, placed.y) || changed;
  return changed;
}

bool Overlays::layout()
{
  bool changed = false;
  for (size_t i = layers_.size(); i-- > 0;) {
    if (i >= layers_.size())
      continue;
    Layer& layer = *layers_[i];
    const auto gone = [](const ElementRef& ref) { return ref.assigned() && (!ref || !ref->IsVisible(true)); };
    if (gone(layer.owner) || (!layer.dialog && (gone(layer.anchor) || (!layer.popover.point && scrolledAway(layer.anchor.get()))))) {
      remove(i);
      changed = true;
      continue;
    }
    const bool moved = !layer.dialog && place(layer);
    changed = moved || changed;
    if (layer.fresh) {
      layer.fresh = false;
      layer.panel->RemoveProperty(Rml::PropertyId::Visibility);
      if (layer.view)
        focusFirst(layer);
      changed = true;
    } else if (layer.placed && !moved) {
      std::exchange(layer.placed, nullptr)();
      changed = true;
    }
  }
  return changed;
}

// --- focus and keys ----------------------------------------------------------

void Overlays::focusFirst(Layer& layer)
{
  Rml::Element* target = layer.root->QuerySelector("[autofocus]");
  const std::vector<Rml::Element*> stops = tabStops(layer.panel);
  if (!target) {
    const auto field = std::find_if(stops.begin(), stops.end(), [](const Rml::Element* e) { return isTextField(e); });
    target = field != stops.end() ? *field : layer.root->QuerySelector("[data-default]");
  }
  if (!target)
    target = layer.panel;
  target->Focus(keyboard_);
}

bool Overlays::moveFocus(Rml::Element* within, bool forward)
{
  const std::vector<Rml::Element*> stops = tabStops(within);
  if (stops.empty())
    return true;
  const auto current = std::find(stops.begin(), stops.end(), focused());
  size_t next = forward ? 0 : stops.size() - 1;
  if (current != stops.end()) {
    const size_t at = static_cast<size_t>(current - stops.begin());
    next = forward ? (at + 1) % stops.size() : (at + stops.size() - 1) % stops.size();
  }
  stops[next]->Focus(true);
  stops[next]->ScrollIntoView(Rml::ScrollAlignment::Nearest);
  return true;
}

bool Overlays::key(const Rml::Event& event)
{
  using namespace Rml::Input;
  const KeyChord chord = chordOf(event);
  if (chord.key == KI_UNKNOWN)
    return false;
  keyboard_ = true;

  Layer* layer = top();
  if (!layer) {
    if ((chord.key == KI_APPS && !chord.modifiers) || (chord.key == KI_F10 && chord.modifiers == KM_SHIFT))
      if (Rml::Element* element = focused()) {
        const dom::Rect rect = dom::rectOf(element);
        Rml::Dictionary parameters;
        parameters["mouse_x"] = rect.x + std::min(rect.width, 16 * runtime_.scale());
        parameters["mouse_y"] = rect.y + std::min(rect.height, 32 * runtime_.scale());
        element->DispatchEvent("contextmenu", parameters);
        return true;
      }
    return false;
  }
  if (layer->key && layer->key(event))
    return true;
  if (layer != top()) // the key closed it and belongs to what is below
    return false;

  if (const KeyConsumer* control = focusedControl(focused()); control && control->wantsKey(chord.key, chord.modifiers))
    return false;
  if (chord.key == KI_ESCAPE && !chord.modifiers) {
    if (!layer->view || layer->view->canLeave())
      close(layer->id);
    return true;
  }
  if (chord.key == KI_TAB && !(chord.modifiers & ~KM_SHIFT))
    return moveFocus(layer->panel, !(chord.modifiers & KM_SHIFT));
  if (layer->dialog && (chord.key == KI_RETURN || chord.key == KI_NUMPADENTER) && !chord.modifiers) {
    // Enter means the default button, unless another one has the focus.
    const Rml::Element* focus = focused();
    const bool other = focus && focus != layer->panel && !isTextField(focus) && focus->GetComputedValues().tab_index() == Rml::Style::TabIndex::Auto;
    if (other || (focus && focus->GetTagName() == "textarea"))
      return false;
    if (Rml::Element* button = layer->root->QuerySelector("[data-default]")) {
      // Lets a field commit what was typed before the dialog reads it. While
      // the button is disabled the user goes on typing.
      Rml::Element* field = isTextField(focus) ? const_cast<Rml::Element*>(focus) : nullptr;
      if (field)
        button->Focus(false);
      if (!dom::disabled(button))
        button->Click();
      else if (field)
        field->Focus(false);
    }
    return true;
  }
  return false;
}

void Overlays::pressed(const Rml::Event& event)
{
  keyboard_ = false;
  const Rml::Element* target = event.GetTargetElement();
  for (size_t i = layers_.size(); i-- > 0;) {
    const Layer& layer = *layers_[i];
    // A press on the anchor is followed by its click, which closes it.
    if (layer.dialog || dom::contains(layer.root, target) || (!layer.popover.point && layer.anchor && dom::contains(layer.anchor.get(), target)))
      break;
    remove(i);
  }
}

} // namespace shard::ui
