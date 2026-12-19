#include "app/pages/library/name_field.h"

#include "shard/library/library_import.h"
#include "widgets/dom.h"

#include <RmlUi/Core/Elements/ElementFormControlInput.h>

#include <exception>
#include <utility>

namespace shard::ui::app {

std::string NameEdit::typed() const { return dom::trimmed(text); }

std::string nameProblem(const std::string& name)
{
  try {
    library::validateClipBasename(name);
    return {};
  } catch (const std::exception& e) {
    return e.what();
  }
}

void showNameField(Rml::Element* label, const NameEdit* edit)
{
  Rml::Element* box = label->GetNextSibling();
  if (box && !box->IsClassSet("rename"))
    box = nullptr;
  dom::flag(label, "data-hidden", edit != nullptr);
  if (!edit) {
    if (box)
      box->GetParentNode()->RemoveChild(box);
    return;
  }
  if (!box) {
    Rml::ElementPtr created = dom::create("div", "rename");
    created->SetAttribute("data-shard-component", "clip-rename");
    created->SetAttribute("data-shard-slot", "rename-form");
    Rml::Element* parent = label->GetParentNode();
    Rml::Element* next = label->GetNextSibling();
    box = next ? parent->InsertBefore(std::move(created), next) : parent->AppendChild(std::move(created));
    Rml::Element* input = dom::addSlot(box, "input", "rename-input", "text rename__input");
    input->SetAttribute("type", "text");
    input->SetAttribute("maxlength", "180");
    input->SetAttribute("aria-label", "File name");
    static_cast<Rml::ElementFormControlInput*>(input)->SetValue(edit->text);
    // A card has its own line for errors.
    if (edit->place != NameEdit::Place::Card)
      dom::addSlot(box, "div", "rename-error", "rename__error");
  }
  dom::attribute(box, "data-shard-state", edit->saving ? "saving" : "editing");
  dom::flag(box->GetChild(0), "aria-invalid", !edit->problem.empty());
  if (Rml::Element* error = box->GetChild(1)) {
    dom::setText(error, edit->problem);
    dom::flag(error, "data-hidden", edit->problem.empty());
  }
}

} // namespace shard::ui::app
