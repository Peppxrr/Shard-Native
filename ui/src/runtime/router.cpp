#include "runtime/router.h"

#include "runtime/runtime.h"

#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Log.h>

#include <algorithm>

namespace shard::ui {

void Router::add(const std::string& id, Factory create, PageOptions options)
{
  auto page = std::make_unique<Page>();
  page->id = id;
  page->create = std::move(create);
  page->options = options;
  pages_.push_back(std::move(page));
}

Router::Page* Router::find(const std::string& id) const
{
  for (const auto& page : pages_)
    if (page->id == id)
      return page.get();
  return nullptr;
}

View* Router::view() const
{
  const Page* page = find(current_);
  return page ? page->view.get() : nullptr;
}

void Router::go(const std::string& id, Params params)
{
  runtime_.later([this, id, params = std::move(params)]() mutable { open(id, std::move(params), Step::Forward); });
}

void Router::back()
{
  runtime_.later([this] {
    if (history_.empty())
      return;
    const auto [id, params] = history_.back();
    open(id, params, Step::Back);
  });
}

bool Router::mayQuit(std::function<void()> quit) { return askToQuit(0, quit); }

// One question at a time: the next page is asked once this one agreed.
bool Router::askToQuit(size_t from, const std::function<void()>& quit)
{
  const Runtime::Scope scope(runtime_);
  for (size_t i = from; i < pages_.size(); ++i)
    if (pages_[i]->view && !pages_[i]->view->mayLeave(View::Leaving::Quit, [this, i, quit] {
          runtime_.later([this, i, quit] { askToQuit(i + 1, quit); });
        }))
      return false;
  quit();
  return true;
}

void Router::open(const std::string& id, Params params, Step step, bool agreed)
{
  const Runtime::Scope scope(runtime_);
  Page* next = find(id);
  if (next && runtime_.unloaded()) {
    current_ = id; // opens with the document
    next->params = std::move(params);
    return;
  }
  Rml::ElementDocument* document = runtime_.document();
  Rml::Element* outlet = document ? document->QuerySelector("[data-shard-slot=\"content\"]") : nullptr;
  if (!next || !outlet) {
    Rml::Log::Message(Rml::Log::LT_ERROR, next ? "The shell has no data-shard-slot=\"content\" for page '%s'" : "Unknown page '%s'", id.c_str());
    return;
  }
  Page* previous = find(current_);
  if (previous == next && next->view) {
    if (step == Step::Back && !history_.empty())
      history_.pop_back();
    next->view->setParams(std::move(params));
    next->view->paramsChanged();
    return;
  }
  if (previous && previous->view) {
    const auto leave = [this, id, params, step] {
      runtime_.later([this, id, params, step] { open(id, params, step, true); });
    };
    if (!agreed && !previous->view->mayLeave(View::Leaving::Page, leave))
      return;
    if (step == Step::Back && !history_.empty())
      history_.pop_back();
    if (step == Step::Forward) {
      history_.emplace_back(previous->id, previous->view->params());
      if (history_.size() > 50)
        history_.erase(history_.begin());
    }
    if (previous->options.keep) {
      previous->root->SetProperty("display", "none");
      previous->view->suspended();
    } else {
      close(*previous);
    }
  }

  current_ = id;
  document->SetAttribute("data-page", id);
  if (next->view) {
    next->root->RemoveProperty("display");
    next->view->setParams(std::move(params));
    next->view->resumed();
  } else {
    Rml::ElementPtr element = document->CreateElement("section");
    element->SetClass("page", true);
    element->SetAttribute("data-shard-page", id);
    next->root = outlet->AppendChild(std::move(element));
    next->view = next->create();
    next->view->mount(runtime_, *next->root, std::move(params));
  }
  markNavigation();
  runtime_.requestFrame();
  for (const auto& callback : callbacks_)
    callback(current_);
}

void Router::close(Page& page)
{
  if (!page.view)
    return;
  page.params = page.view->params();
  page.view->unmount();
  page.view.reset();
  if (page.root && page.root->GetParentNode())
    page.root->GetParentNode()->RemoveChild(page.root);
  page.root = nullptr;
}

void Router::markNavigation()
{
  Rml::ElementList links;
  runtime_.document()->QuerySelectorAll(links, "[data-shard-nav]");
  for (Rml::Element* link : links) {
    if (link->GetAttribute<Rml::String>("data-shard-nav", "") == current_)
      link->SetAttribute("aria-current", "page");
    else
      link->RemoveAttribute("aria-current");
  }
}

void Router::closeAll()
{
  const Runtime::Scope scope(runtime_);
  for (const auto& page : pages_)
    close(*page);
}

bool Router::mayUnload() const
{
  return std::all_of(pages_.begin(), pages_.end(), [](const auto& page) { return !page->view || page->view->mayUnload(); });
}

void Router::remount()
{
  const std::string id = std::exchange(current_, {});
  if (const Page* page = find(id))
    open(id, page->params, Step::Again);
  if (current_.empty())
    current_ = id; // the shell is broken; a better one may follow
}

} // namespace shard::ui
