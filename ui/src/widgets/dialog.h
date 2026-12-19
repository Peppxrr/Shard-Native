// Dialogs. The content is a view with its own RML file:
//
//   class AddGame final : public DialogView {
//     std::string source() const override { return "rml/add-game.rml"; }
//     void mounted() override { on("#add", "click", [this](Rml::Event&) { add(); close(); }); }
//   };
//   openDialog({.title = "Add game", .owner = root()}, std::make_unique<AddGame>());
//
// The file holds the two parts below the title:
//
//   <div data-shard-slot="modal-body">...</div>
//   <footer data-shard-slot="modal-footer">
//     <button variant="default" data-close>Cancel</button>
//     <button id="add" variant="primary" data-default>Add game</button>
//   </footer>
//
// data-close closes, data-default is what Enter presses, autofocus gets the
// focus first. Escape and the close button ask canLeave().
#pragma once

#include "widgets/overlays.h"

#include <functional>
#include <memory>
#include <string>

namespace shard::ui {

struct DialogOptions {
  std::string title, subtitle;
  // The element that opened it, usually the page's root(). The dialog closes
  // when that goes away. Null for something that belongs to the whole app.
  Rml::Element* owner = nullptr;
  std::string modal;       // data-shard-modal
  int width = 480;         // dp: 480 for forms and questions, 720 for results
  bool closeButton = true; // top right
  std::function<void()> closed;
};

class DialogView : public View {
protected:
  void close() { Overlays::get().close(id_); }
  LayerId id() const { return id_; }

private:
  friend LayerId openDialog(DialogOptions, std::unique_ptr<DialogView>);
  LayerId id_ = 0;
};

LayerId openDialog(DialogOptions options, std::unique_ptr<DialogView> view);

struct ConfirmOptions {
  std::string title;
  std::string text; // one or two sentences
  std::string confirm = "OK";
  std::string cancel = "Cancel";
  std::string alternative; // a third button, "Discard changes"
  bool danger = false;     // Enter then means Cancel
  Rml::Element* owner = nullptr;
};

enum class Answer { Cancel, Confirm, Alternative };

// `answered` runs once, unless the owner goes away first.
LayerId confirm(ConfirmOptions options, std::function<void(Answer)> answered);

} // namespace shard::ui
