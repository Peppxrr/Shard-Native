#include "widgets/toast.h"

#include "widgets/toast_host.h"

#include <algorithm>

namespace shard::ui {

namespace {

constexpr double kSeconds = 3.5;
constexpr size_t kMost = 3;
ToastHost* g_toasts = nullptr;

} // namespace

ToastHost::ToastHost(Overlays& overlays) : overlays_(overlays)
{
  g_toasts = this;
  hook_ = overlays.runtime().onFrame([this] {
    expire();
    return false;
  });
  layoutHook_ = overlays.runtime().onLayout([this] { return place(); });
}

ToastHost::~ToastHost()
{
  if (g_toasts == this)
    g_toasts = nullptr;
}

void ToastHost::show(const std::string& text, ToastKind kind, ToastAction action, const std::string& detail)
{
  Rml::Element* host = overlays_.host();
  if (!host)
    return;
  if (!stack_)
    stack_ = dom::add(host, "div", "toasts");
  for (const auto& old : toasts_)
    if (old->text == text) {
      dismiss(old.get());
      break;
    }
  while (toasts_.size() >= kMost)
    dismiss(toasts_.front().get());

  auto entry = std::make_unique<Entry>();
  Entry* raw = entry.get();
  const char* state = kind == ToastKind::Error ? "error" : kind == ToastKind::Ok ? "ok" : "info";
  Rml::Element* element = dom::add(stack_.get(), "div", std::string("toast toast--") + state);
  entry->element = element;
  entry->text = text;
  element->SetAttribute("data-shard-component", "toast");
  element->SetAttribute("data-shard-state", state);
  element->SetAttribute("role", kind == ToastKind::Error ? "alert" : "status");
  dom::add(element, "shard-icon", "toast__icon")->SetAttribute("name", kind == ToastKind::Error ? "warning" : kind == ToastKind::Ok ? "check" : "info");
  Rml::Element* words = dom::add(element, "div", "toast__text");
  dom::setText(dom::add(words, "span"), text);
  if (!detail.empty())
    dom::setText(dom::add(words, "span", "toast__detail"), detail);
  if (!action.label.empty()) {
    Rml::Element* b = dom::add(element, "button", "toast__action");
    dom::setText(b, action.label);
    entry->listeners.add(b, "click", [this, raw, run = std::move(action.run)](Rml::Event&) {
      const auto keep = run;
      dismiss(raw);
      if (keep)
        keep();
    });
  }
  Rml::Element* close = dom::add(element, "button", "toast__close");
  close->SetAttribute("variant", "icon");
  close->SetAttribute("icon", "x");
  close->SetAttribute("aria-label", "Dismiss");
  entry->listeners.add(close, "click", [this, raw](Rml::Event&) { dismiss(raw); });
  entry->stays = kind == ToastKind::Error;
  entry->until = runtime::now() + kSeconds;
  entry->timer = runtime::after(kSeconds, [] {}); // wakes the loop, expire() does the rest
  toasts_.push_back(std::move(entry));
}

void ToastHost::dismiss(Entry* entry)
{
  const auto it = std::find_if(toasts_.begin(), toasts_.end(), [&](const auto& t) { return t.get() == entry; });
  if (it == toasts_.end())
    return;
  // It may be one of its own buttons that asked.
  auto gone = std::make_shared<std::unique_ptr<Entry>>(std::move(*it));
  toasts_.erase(it);
  if (Rml::Element* element = (*gone)->element.get())
    element->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::None));
  runtime::cancelTimer((*gone)->timer);
  runtime::post([gone] {
    (*gone)->listeners.clear();
    if (Rml::Element* element = (*gone)->element.get())
      element->GetParentNode()->RemoveChild(element);
  });
}

void ToastHost::expire()
{
  const double now = runtime::now();
  for (size_t i = toasts_.size(); i-- > 0;) {
    Entry& entry = *toasts_[i];
    if (!entry.element) {
      toasts_.erase(toasts_.begin() + static_cast<ptrdiff_t>(i)); // the shell was reloaded
    } else if (!entry.stays && now >= entry.until) {
      if (entry.element->IsPseudoClassSet("hover")) {
        entry.until = now + 1;
        entry.timer = runtime::after(1, [] {});
      } else {
        dismiss(&entry);
      }
    }
  }
}

// Above a bar at the bottom of the page, such as the one with unsaved changes:
// its buttons have to stay within reach.
bool ToastHost::place()
{
  if (!stack_ || toasts_.empty())
    return false;
  Rml::Element* bar = stack_->GetOwnerDocument()->QuerySelector("[data-bottom-bar]");
  const float height = bar && bar->IsVisible(true) ? bar->GetOffsetHeight() : 0;
  if (height == raised_)
    return false;
  raised_ = height;
  stack_->SetProperty(Rml::PropertyId::MarginBottom, Rml::Property(height, Rml::Unit::PX));
  return true;
}

void toast(const std::string& text, ToastKind kind, ToastAction action, const std::string& detail)
{
  if (g_toasts)
    g_toasts->show(text, kind, std::move(action), detail);
}

} // namespace shard::ui
