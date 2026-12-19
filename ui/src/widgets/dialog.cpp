#include "widgets/dialog.h"

namespace shard::ui {

namespace {

class ConfirmView final : public DialogView {
public:
  ConfirmView(ConfirmOptions options, std::shared_ptr<Answer> answer) : options_(std::move(options)), answer_(std::move(answer)) {}
  std::string source() const override { return {}; }

  void mounted() override
  {
    dom::setText(dom::addSlot(root(), "div", "modal-body", "modal__body"), options_.text);
    Rml::Element* footer = dom::addSlot(root(), "footer", "modal-footer", "modal__foot");
    Rml::Element* cancel = button(footer, "default", options_.cancel, Answer::Cancel);
    if (!options_.alternative.empty())
      button(footer, "default", options_.alternative, Answer::Alternative);
    Rml::Element* confirm = button(footer, options_.danger ? "danger" : "primary", options_.confirm, Answer::Confirm);
    (options_.danger ? cancel : confirm)->SetAttribute("data-default", "");
    (options_.danger ? cancel : confirm)->SetAttribute("autofocus", "");
  }

private:
  Rml::Element* button(Rml::Element* footer, const char* variant, const std::string& label, Answer answer)
  {
    Rml::Element* element = dom::add(footer, "button");
    element->SetAttribute("variant", variant);
    element->SetAttribute("data-answer", answer == Answer::Confirm ? "confirm" : answer == Answer::Alternative ? "alternative" : "cancel");
    dom::setText(element, label);
    on(element, "click", [this, answer](Rml::Event&) {
      *answer_ = answer;
      close();
    });
    return element;
  }

  ConfirmOptions options_;
  std::shared_ptr<Answer> answer_;
};

} // namespace

LayerId openDialog(DialogOptions options, std::unique_ptr<DialogView> view)
{
  Overlays& overlays = Overlays::get();
  if (!overlays.host())
    return 0;
  overlays.closePopovers();

  auto layer = std::make_unique<Overlays::Layer>();
  layer->dialog = true;
  layer->owner = options.owner;
  layer->closed = std::move(options.closed);

  layer->root = dom::add(overlays.host(), "div", "modal");
  layer->root->SetAttribute("data-shard-component", "modal");
  if (!options.modal.empty())
    layer->root->SetAttribute("data-shard-modal", options.modal);
  // Two shields instead of one: the window buttons stay usable, and the rest of
  // the title bar still moves the window.
  dom::add(layer->root, "div", "modal__drag")->SetAttribute("data-app-region", "drag");
  dom::add(layer->root, "div", "modal__shield");

  Rml::Element* panel = layer->panel = dom::addSlot(layer->root, "div", "modal-panel", "modal__panel");
  panel->SetAttribute("role", "dialog");
  panel->SetAttribute("aria-modal", "true");
  panel->SetProperty(Rml::PropertyId::Width, Rml::Property(static_cast<float>(options.width), Rml::Unit::DP));

  if (!options.title.empty() || options.closeButton) {
    Rml::Element* header = dom::addSlot(panel, "header", "modal-header", "modal__head");
    Rml::Element* heading = dom::addSlot(header, "div", "modal-heading", "modal__heading");
    dom::setText(dom::addSlot(heading, "div", "modal-title", "modal__title"), options.title);
    if (!options.subtitle.empty())
      dom::setText(dom::addSlot(heading, "div", "modal-subtitle", "modal__sub"), options.subtitle);
    if (options.closeButton) {
      Rml::Element* close = dom::add(header, "button", "modal__close");
      close->SetAttribute("variant", "icon");
      close->SetAttribute("icon", "x");
      close->SetAttribute("aria-label", "Close");
      close->SetAttribute("data-close", "");
    }
  }
  Rml::Element* content = dom::add(panel, "div", "modal__content");
  DialogView* raw = view.get();
  layer->view = std::move(view);
  Rml::Element* root = layer->root;
  const LayerId id = overlays.push(std::move(layer)).id;
  raw->id_ = id;
  // The close buttons, wherever the view puts them.
  auto listeners = std::make_shared<Listeners>();
  listeners->add(root, "click", [id, raw](Rml::Event& event) {
    for (Rml::Element* e = event.GetTargetElement(); e && e != event.GetCurrentElement(); e = e->GetParentNode())
      if (e->HasAttribute("data-close")) {
        if (Overlays::get().isOpen(id) && raw->canLeave())
          Overlays::get().close(id);
        return;
      }
  });
  overlays.top()->key = [listeners](const Rml::Event&) { return false; };
  raw->mount(overlays.runtime(), *content, {});
  return id;
}

LayerId confirm(ConfirmOptions options, std::function<void(Answer)> answered)
{
  auto answer = std::make_shared<Answer>(Answer::Cancel);
  DialogOptions dialog;
  dialog.title = options.title;
  dialog.owner = options.owner;
  dialog.modal = "confirm";
  dialog.closeButton = false;
  dialog.closed = [answer, answered = std::move(answered), hasOwner = options.owner != nullptr, owner = ElementRef(options.owner)] {
    if (answered && (!hasOwner || owner))
      answered(*answer);
  };
  return openDialog(std::move(dialog), std::make_unique<ConfirmView>(std::move(options), answer));
}

} // namespace shard::ui
