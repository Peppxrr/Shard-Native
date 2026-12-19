// Keeps the toasts. Pages only need toast.h.
#pragma once

#include "widgets/overlays.h"
#include "widgets/toast.h"

#include <memory>
#include <vector>

namespace shard::ui {

class ToastHost {
public:
  explicit ToastHost(Overlays& overlays);
  ~ToastHost();
  void show(const std::string& text, ToastKind kind, ToastAction action, const std::string& detail);

private:
  struct Entry {
    ElementRef element;
    Listeners listeners;
    std::string text;
    bool stays = false;
    double until = 0;
    runtime::TimerId timer = 0;
  };
  void dismiss(Entry* entry);
  void expire();
  bool place();

  Overlays& overlays_;
  ElementRef stack_;
  std::vector<std::unique_ptr<Entry>> toasts_;
  std::shared_ptr<void> hook_, layoutHook_;
  float raised_ = 0;
};

} // namespace shard::ui
