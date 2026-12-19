#include "runtime/view.h"

#include "runtime/runtime.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/DataTypeRegister.h>
#include <RmlUi/Core/Log.h>

namespace shard::ui {

bool View::mount(Runtime& runtime, Rml::Element& root, Params params)
{
  runtime_ = &runtime;
  root_ = &root;
  params_ = std::move(params);
  std::string rml;
  const bool found = source().empty() || runtime.files().read(source(), rml);
  if (!found)
    Rml::Log::Message(Rml::Log::LT_ERROR, "Cannot read %s", source().c_str());
  bind();
  root.SetInnerRML(rml);
  mounted();
  return found;
}

void View::unmount()
{
  if (!root_)
    return;
  unmounted();
  kept_.clear();
  listeners_.clear();
  // Data models have to outlive the elements that show them.
  root_->SetInnerRML("");
  for (const Model& model : models_)
    runtime_->context().RemoveDataModel(model.name);
  models_.clear();
  root_ = nullptr;
}

Rml::Element* View::find(const std::string& selector) const
{
  return root_ ? root_->QuerySelector(selector) : nullptr;
}

void View::on(const std::string& selector, const std::string& event, EventHandler handler)
{
  Rml::ElementList elements;
  root_->QuerySelectorAll(elements, selector);
  if (elements.empty())
    Rml::Log::Message(Rml::Log::LT_WARNING, "%s has no element '%s'", source().c_str(), selector.c_str());
  for (Rml::Element* element : elements)
    listeners_.add(element, event, handler);
}

void View::shortcut(const std::string& keys, std::function<void()> handler, ShortcutOptions options)
{
  keep(runtime_->shortcuts().add(keys, root_, std::move(handler), options));
}

Rml::DataModelConstructor View::model(const std::string& name)
{
  // Types of its own: a page declares its structs every time it opens, and
  // declaring one twice in the same register is an error.
  auto types = std::make_shared<Rml::DataTypeRegister>();
  auto constructor = runtime_->context().CreateDataModel(name, types.get());
  if (constructor)
    models_.push_back({name, std::move(types)});
  return constructor;
}

} // namespace shard::ui
