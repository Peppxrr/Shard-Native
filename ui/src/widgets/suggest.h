// A list under a text field that follows what is typed there:
//
//   programs_.open({.field = input, .anchor = box, .chosen = [this](const std::string& exe) { use(exe); }});
//   programs_.setItems({{.value = "game.exe", .detail = "The Game"}});
//   programs_.filter("gam"); // on every change of the field
//
// The field keeps the focus. The arrow keys move in the list, Enter takes the
// marked row, Escape closes it. What is not on the list can be used as well: the
// last row offers it.
#pragma once

#include "widgets/overlays.h"

#include <functional>
#include <string>
#include <vector>

namespace shard::ui {

struct Suggestion {
  std::string value;
  std::string detail;  // found as well
  std::string picture; // path of an image file
  std::string icon = "app"; // without a picture
};

// Those with the text in them, the ones that start with it first. `text` is
// compared without regard to case.
std::vector<size_t> matching(const std::vector<Suggestion>& items, const std::string& text);

struct SuggestOptions {
  Rml::Element* field = nullptr;  // the input
  Rml::Element* anchor = nullptr; // the box around it; the field itself without one
  std::string label;              // aria-label
  std::string current;            // marked while everything is shown
  // What typed text stands for, empty if it is no value.
  std::function<std::string(const std::string&)> valueOf;
  std::function<void(const std::string& value)> chosen; // after the list is gone
};

class Suggestions {
public:
  Suggestions() = default;
  Suggestions(const Suggestions&) = delete;
  Suggestions& operator=(const Suggestions&) = delete;
  ~Suggestions() { close(); }

  void open(SuggestOptions options);
  void close();
  bool isOpen() const;
  // Whether the pointer is in the list or in the box around the field: a press
  // there takes the focus from the field, but is about this list.
  bool holdsPointer() const;

  void setItems(std::vector<Suggestion> items);
  // Instead of an empty list.
  void setMessage(std::string message);
  // Empty shows all of them.
  void filter(const std::string& typed);

private:
  struct Row {
    Rml::Element* element = nullptr;
    std::string value;
  };
  void build();
  void mark(int row, bool scroll);
  bool key(const Rml::Event& event);
  void choose(int row);
  int rowAt(Rml::Element* element) const;

  SuggestOptions options_;
  LayerId id_ = 0;
  ElementRef panel_, field_;
  Rml::Element* list_ = nullptr; // in the panel
  std::vector<Suggestion> items_;
  std::vector<Row> rows_;
  std::string typed_, message_;
  int marked_ = -1;
  Listeners listeners_;
};

} // namespace shard::ui
