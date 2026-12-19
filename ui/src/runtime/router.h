// Which page is open. Pages live in the shell's data-shard-slot="content"; an
// element with data-shard-nav="<page>" anywhere in the window opens one and
// carries aria-current="page" while it is open.
#pragma once

#include "runtime/view.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::ui {

class Router {
public:
  using Factory = std::function<std::unique_ptr<View>()>;
  explicit Router(Runtime& runtime) : runtime_(runtime) {}

  struct PageOptions {
    // Hide instead of destroy when the user goes elsewhere: scroll position and
    // data survive, and so does their memory.
    bool keep = false;
  };
  // `id` is also the page's data-shard-page value.
  void add(const std::string& id, Factory create) { add(id, std::move(create), PageOptions{}); }
  void add(const std::string& id, Factory create, PageOptions options);
  bool has(const std::string& id) const { return find(id) != nullptr; }

  // Takes effect after the current event, so handlers may call it freely.
  void go(const std::string& id, Params params = {});
  void back();
  bool canGoBack() const { return !history_.empty(); }
  // Runs `quit` when every open page agrees, at once or after its question.
  // False: a page is asking, and `quit` runs only if the user agrees.
  bool mayQuit(std::function<void()> quit);

  const std::string& current() const { return current_; }
  View* view() const;
  void onChange(std::function<void(const std::string& id)> callback) { callbacks_.push_back(std::move(callback)); }

  // Runtime only: build the open page again in a new shell, or close everything.
  bool mayUnload() const;
  void remount();
  void closeAll();

private:
  struct Page {
    std::string id;
    Factory create;
    PageOptions options;
    std::unique_ptr<View> view;
    Rml::Element* root = nullptr;
    Params params; // the last ones, to build it again
  };
  Page* find(const std::string& id) const;
  enum class Step { Forward, Back, Again };
  void open(const std::string& id, Params params, Step step, bool agreed = false);
  bool askToQuit(size_t from, const std::function<void()>& quit);
  void close(Page& page);
  void markNavigation();

  Runtime& runtime_;
  std::vector<std::unique_ptr<Page>> pages_;
  std::string current_;
  std::vector<std::pair<std::string, Params>> history_;
  std::vector<std::function<void(const std::string&)>> callbacks_;
};

} // namespace shard::ui
