// One page, or any other piece of UI with its own RML file and code.
//
//   class LibraryPage : public View {
//     std::string source() const override { return "rml/library.rml"; }
//     void bind() override { model("library").Bind("count", &count_); }
//     void mounted() override { on("#refresh", "click", [this](Rml::Event&) { refresh(); }); }
//   };
//
// The RML file is a fragment: what goes inside the page, without <rml>, <head>
// or <body>. Everything registered through on(), shortcut(), model() and keep()
// ends with the view.
#pragma once

#include "runtime/listeners.h"
#include "runtime/shortcuts.h"

#include <RmlUi/Core/DataModelHandle.h>

#include <map>
#include <string>
#include <vector>

namespace Rml {
class DataTypeRegister;
}

namespace shard::ui {

class Runtime;
using Params = std::map<std::string, std::string>;

class View {
public:
  View() = default;
  View(const View&) = delete;
  View& operator=(const View&) = delete;
  virtual ~View() = default;

  virtual std::string source() const = 0;

  // Before the RML is parsed. Data models have to exist by then.
  virtual void bind() {}
  // Elements exist; sizes do not until the first frame.
  virtual void mounted() {}
  // Before the elements go away.
  virtual void unmounted() {}
  // The same page was opened again with other parameters.
  virtual void paramsChanged() {}
  // Pages registered with keep: hidden, and visible again.
  virtual void suspended() {}
  virtual void resumed() {}
  // False keeps the user on this page.
  virtual bool canLeave() { return true; }
  // For pages that ask first, for example about unsaved changes: show the
  // question, return false and run `leave` once the user agrees. On Quit every
  // open page is asked, hidden ones too.
  enum class Leaving { Page, Quit };
  virtual bool mayLeave(Leaving why, std::function<void()> /*leave*/) { return why == Leaving::Quit || canLeave(); }

  // The window has been in the tray for a while and would like to let go of its
  // pages. They are built again, with the same parameters, when it comes back.
  // False if something would be lost, such as unsaved changes.
  virtual bool mayUnload() { return true; }

  Rml::Element* root() const { return root_; }
  const Params& params() const { return params_; }
  std::string param(const std::string& name, const std::string& fallback = {}) const
  {
    const auto it = params_.find(name);
    return it == params_.end() ? fallback : it->second;
  }

  // Used by the router and by overlays.
  bool mount(Runtime& runtime, Rml::Element& root, Params params);
  void unmount();
  void setParams(Params params) { params_ = std::move(params); }

protected:
  Runtime& runtime() const { return *runtime_; }
  // First match below the page, by RCSS selector.
  Rml::Element* find(const std::string& selector) const;
  void on(Rml::Element* element, const std::string& event, EventHandler handler) { listeners_.add(element, event, std::move(handler)); }
  void on(const std::string& selector, const std::string& event, EventHandler handler);
  // Works while this view is on screen and no dialog covers it.
  void shortcut(const std::string& keys, std::function<void()> handler, ShortcutOptions options = {});
  // Use the name in the RML as data-model="name".
  Rml::DataModelConstructor model(const std::string& name);
  // Holds subscriptions, jobs and the like until the view is unmounted.
  template <class T> void keep(T&& handle) { kept_.push_back(std::make_shared<std::decay_t<T>>(std::forward<T>(handle))); }

private:
  Runtime* runtime_ = nullptr;
  Rml::Element* root_ = nullptr;
  Params params_;
  Listeners listeners_;
  struct Model {
    std::string name;
    std::shared_ptr<Rml::DataTypeRegister> types;
  };
  std::vector<Model> models_;
  std::vector<std::shared_ptr<void>> kept_;
};

} // namespace shard::ui
