// The developer console: the live log of the app and the capture core.
// docs/UI-DESIGN.md "Developer console".
#include "app/app.h"
#include "app/pages/console/log_view.h"
#include "app/pages/pages.h"
#include "runtime/runtime.h"
#include "services/dev_console.h"
#include "services/text.h"
#include "widgets/control.h"
#include "widgets/dom.h"
#include "widgets/field.h"

#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace shard::ui::app {

namespace {

using console::Line;

constexpr float kRowHeight = 20; // dp, as in console.rcss
constexpr size_t kNone = static_cast<size_t>(-1);

std::string countOf(size_t count, const char* one, const char* many)
{
  return services::withThousands(static_cast<int64_t>(count)) + " " + (count == 1 ? one : many);
}

class ConsolePage final : public View {
public:
  std::string source() const override { return "rml/console.rml"; }

  void bind() override
  {
    const auto& fixture = runtime().fixture();
    const std::string scenario = fixture.is_object() ? fixture.value("scenario", "") : "";
    log_.setFilters(console::filtersFrom(recall("console.filters", nlohmann::json())));
    log_.load(scenario.empty() || scenario == "empty" ? services().diagnostics().consoleHistory() : console::sampleLines(scenario));

    auto data = model("console");
    const auto choice = [&](const char* name, std::string console::Filters::*member) {
      data.BindFunc(
          name, [this, member](Rml::Variant& out) { out = (log_.filters().*member).empty() ? Rml::String("all") : log_.filters().*member; },
          [this, member](const Rml::Variant& in) {
            const auto value = in.Get<Rml::String>();
            filter([&](console::Filters& filters) { filters.*member = value == "all" ? "" : value; });
          });
    };
    choice("source", &console::Filters::source);
    choice("severity", &console::Filters::severity);
    data.BindFunc("text", [this](Rml::Variant& out) { out = log_.filters().text; },
                  [this](const Rml::Variant& in) { filter([&](console::Filters& filters) { filters.text = in.Get<Rml::String>(); }); });
    data.BindFunc("stats", [this](Rml::Variant& out) { out = log_.filters().bufferStats; },
                  [this](const Rml::Variant& in) { filter([&](console::Filters& filters) { filters.bufferStats = in.Get<bool>(); }); });
    data.BindFunc("paused", [this](Rml::Variant& out) { out = log_.paused(); });
    data.BindFunc("shown", [this](Rml::Variant& out) { out = static_cast<int>(log_.size()); });
    data.BindFunc("total", [this](Rml::Variant& out) { out = static_cast<int>(log_.total()); });
    data.BindFunc("notice", [this](Rml::Variant& out) { out = log_.notice(); });
    data.BindFunc("counts", [this](Rml::Variant& out) {
      out = log_.size() == log_.total() ? countOf(log_.total(), "message", "messages")
                                        : services::withThousands(static_cast<int64_t>(log_.size())) + " of " + countOf(log_.total(), "message", "messages");
    });
    data.BindFunc("live", [this](Rml::Variant& out) {
      out = log_.waiting() == 0 ? Rml::String("Paused") : "Paused, " + countOf(log_.waiting(), "new message", "new messages");
    });
    data.Bind("following", &following_);
    data.Bind("action", &action_);
    data.Bind("feedback", &feedback_);
    data.Bind("failed", &failed_);
    data.Bind("selected", &selected_);
    data.Bind("line_name", &lineName_);
    data.Bind("line_time", &lineTime_);
    data.Bind("line_source", &lineSource_);
    data.Bind("line_severity", &lineSeverity_);

    const auto action = [&](const char* name, void (ConsolePage::*run)()) {
      data.BindEventCallback(name, [this, run](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { (this->*run)(); });
    };
    action("pause", &ConsolePage::togglePause);
    action("copy", &ConsolePage::copyMatching);
    action("clear", &ConsolePage::clear);
    action("export", &ConsolePage::exportSession);
    action("latest", &ConsolePage::jumpToLatest);
    action("show_all", &ConsolePage::showAll);
    action("copy_line", &ConsolePage::copyLine);
    action("close_line", &ConsolePage::closeLine);
    model_ = data.GetModelHandle();

    keep(services().diagnostics().consoleLines.subscribe([this](const std::vector<Line>& lines) {
      dropped(log_.add(lines));
      refresh();
    }));
    keep(runtime().onLayout([this] { return layout(); }));
  }

  void mounted() override
  {
    list_ = find("#console-list");
    space_ = find("#console-space");
    text_ = find("#console-text");
    on(list_, "scroll", [this](Rml::Event&) {
      const bool end = atEnd();
      if (end != following_) {
        following_ = end;
        model_.DirtyVariable("following");
      }
    });
    on(list_, "click", [this](Rml::Event& event) {
      for (Rml::Element* e = event.GetTargetElement(); e && e != list_; e = e->GetParentNode())
        for (const Row& row : rows_)
          if (row.element == e && row.index < log_.size())
            select(row.index);
    });
    on(list_, "keydown", [this](Rml::Event& event) {
      if (keyDown(event))
        event.StopPropagation();
    });
    on(root(), "keydown", [this](Rml::Event& event) {
      if (selected_ && event.GetParameter("key_identifier", 0) == Rml::Input::KI_ESCAPE)
        closeLine();
    });
    // The message can be selected and copied, not changed.
    on(text_, "change", [this](Rml::Event&) { setValue(text_, lineText_); });
    shortcut("/", [this] {
      if (auto* search = dynamic_cast<FieldElement*>(find("#console-search")))
        search->focusInput(true);
    });
    shortcut("Ctrl+F", [this] {
      if (auto* search = dynamic_cast<FieldElement*>(find("#console-search")))
        search->focusInput(true);
    }, {.whileTyping = true});
  }

  void unmounted() override
  {
    if (feedbackTimer_)
      runtime::cancelTimer(feedbackTimer_);
    alive_.reset();
  }

private:
  struct Row {
    Rml::Element *element = nullptr, *time = nullptr, *severity = nullptr, *source = nullptr, *message = nullptr;
    size_t index = kNone; // in log_
    int64_t id = 0;
  };

  // --- the list ----------------------------------------------------------------

  float rowHeight() const { return std::round(kRowHeight * runtime().scale()); }
  bool atEnd() const { return list_->GetScrollTop() + list_->GetClientHeight() >= rowHeight() * (static_cast<float>(log_.size()) - 0.5f); }

  void refresh() { model_.DirtyAllVariables(); }

  // Keeps the same lines in view when old ones went away above them.
  void dropped(size_t count)
  {
    offset_ += count;
    if (count > 0 && !following_ && list_)
      list_->SetScrollTop(list_->GetScrollTop() - rowHeight() * static_cast<float>(count));
  }

  bool layout()
  {
    if (!list_)
      return false;
    const float row = rowHeight();
    if (dom::setPixels(space_, Rml::PropertyId::Height, row * static_cast<float>(log_.size()))) {
      runtime().requestFrame(); // the scroll range is only known after this
      return true;
    }
    if (showLine_ < log_.size()) {
      const float top = row * static_cast<float>(showLine_), view = list_->GetClientHeight();
      if (top < list_->GetScrollTop())
        list_->SetScrollTop(top);
      else if (top + row > list_->GetScrollTop() + view)
        list_->SetScrollTop(top + row - view);
    } else if (following_) {
      list_->SetScrollTop(list_->GetScrollHeight() - list_->GetClientHeight());
    }
    showLine_ = kNone;
    return place(row);
  }

  // Only the rows in view exist. Which element shows a line depends on how many
  // lines there ever were, so that scrolling and new lines refill few of them.
  bool place(float height)
  {
    const size_t count = log_.size();
    const size_t wanted = static_cast<size_t>(std::ceil(list_->GetClientHeight() / height)) + 2;
    const size_t first = std::min(count, static_cast<size_t>(std::max(0.f, list_->GetScrollTop()) / height));
    const size_t end = std::min(count, first + wanted);
    bool changed = false;
    if (rows_.size() < wanted) {
      while (rows_.size() < wanted)
        rows_.push_back(createRow());
      for (Row& row : rows_) // each has another place in the turn now
        hide(row);
      changed = true;
    }
    for (Row& row : rows_)
      if (row.index != kNone)
        row.index = count; // not in use, unless the loop below says so
    for (size_t i = first; i < end; ++i) {
      Row& row = rows_[(offset_ + i) % rows_.size()];
      row.index = i;
      changed = dom::setPixels(row.element, Rml::PropertyId::Top, height * static_cast<float>(i)) || changed;
      const Line& line = log_.at(i);
      if (row.id != *line.id) {
        fill(row, line);
        changed = true;
      }
      const bool marked = selected_ && *line.id == lineId_;
      dom::attribute(row.element, "aria-selected", marked ? "true" : "false");
    }
    for (Row& row : rows_)
      if (row.index >= end && row.id != 0) {
        hide(row);
        changed = true;
      }
    return changed;
  }

  static void hide(Row& row)
  {
    row.element->SetProperty("display", "none");
    dom::attribute(row.element, "aria-selected", "false");
    row.index = kNone;
    row.id = 0;
  }

  Row createRow()
  {
    Row row;
    row.element = dom::addSlot(space_, "div", "console-row", "log__row");
    row.time = dom::addSlot(row.element, "span", "console-time", "log__time");
    row.severity = dom::addSlot(row.element, "span", "console-severity", "log__severity");
    row.source = dom::addSlot(row.element, "span", "console-source", "log__source");
    row.message = dom::addSlot(row.element, "span", "console-message", "log__message");
    return row;
  }

  static void fill(Row& row, const Line& line)
  {
    if (row.id == 0)
      row.element->RemoveProperty("display");
    row.id = *line.id;
    const std::string severity = console::severityOf(line);
    dom::attribute(row.element, "data-severity", severity);
    dom::attribute(row.element, "data-source", services::consoleSource(line));
    dom::setText(row.time, console::clockTime(line.t));
    dom::setText(row.severity, severity);
    dom::setText(row.source, console::sourceLabel(line));
    dom::setText(row.message, console::rowText(line.text));
  }

  void jumpToLatest()
  {
    following_ = true;
    showLine_ = kNone;
    refresh();
  }

  bool keyDown(Rml::Event& event)
  {
    using namespace Rml::Input;
    const size_t count = log_.size();
    const bool ctrl = event.GetParameter("ctrl_key", 0) != 0;
    const int key = event.GetParameter("key_identifier", 0);
    if (key == KI_SPACE)
      return togglePause(), true;
    if (count == 0)
      return false;
    const size_t page = static_cast<size_t>(std::max(1.f, list_->GetClientHeight() / rowHeight() - 1));
    const size_t at = selected_ ? log_.find(lineId_) : count;
    switch (key) {
    case KI_UP: select(at < count ? (at > 0 ? at - 1 : 0) : count - 1); return true;
    case KI_DOWN: select(at < count ? std::min(at + 1, count - 1) : count - 1); return true;
    case KI_PRIOR: select(at < count ? (at > page ? at - page : 0) : count - 1); return true;
    case KI_NEXT: select(at < count ? std::min(at + page, count - 1) : count - 1); return true;
    case KI_HOME: select(0); return true;
    case KI_END: jumpToLatest(); return true;
    case KI_C:
      if (ctrl && selected_)
        return copyLine(), true;
      return false;
    default: return false;
    }
  }

  // --- filters -----------------------------------------------------------------

  void filter(const std::function<void(console::Filters&)>& change)
  {
    console::Filters filters = log_.filters();
    change(filters);
    log_.setFilters(filters);
    remember("console.filters", console::toJson(filters));
    const size_t line = selected_ ? log_.find(lineId_) : log_.size();
    showLine_ = line < log_.size() ? line : kNone; // the chosen line stays in view
    following_ = showLine_ == kNone;
    refresh();
  }

  void showAll()
  {
    filter([](console::Filters& filters) { filters = {.bufferStats = true}; });
  }

  // --- one line ----------------------------------------------------------------

  void select(size_t index)
  {
    const Line& line = log_.at(index);
    selected_ = true;
    lineId_ = *line.id;
    lineSeverity_ = console::severityOf(line);
    lineName_ = lineSeverity_ == "error" ? "Error" : lineSeverity_ == "warn" ? "Warning" : lineSeverity_ == "debug" ? "Debug" : "Info";
    lineSource_ = console::sourceLabel(line);
    lineTime_ = services().system().formatDate(line.t, services::DateStyle::ShortDate) + ", " + console::clockTime(line.t);
    lineText_ = line.text;
    lineCopy_ = services::consoleText({line});
    setValue(text_, lineText_);
    showLine_ = index;
    following_ = false; // reading something; "Jump to latest" goes on
    refresh();
  }

  void closeLine()
  {
    selected_ = false;
    following_ = following_ || atEnd();
    refresh();
  }

  void copyLine() { copy(lineCopy_, "Message copied"); }

  // --- actions -----------------------------------------------------------------

  void togglePause()
  {
    dropped(log_.setPaused(!log_.paused()));
    refresh();
  }

  void copyMatching() { copy(services::consoleText(log_.matching()), countOf(log_.size(), "message", "messages") + " copied"); }

  void copy(const std::string& text, const std::string& done)
  {
    action_ = "copying";
    services().system().copyText(text, safe([this, done](services::Status status) { finished(status ? done : status.error(), !status); }));
    refresh();
  }

  void clear()
  {
    services().diagnostics().clearConsole();
    log_.clear();
    selected_ = false;
    following_ = true;
    finished("", false);
  }

  void exportSession()
  {
    if (action_ == "exporting")
      return;
    action_ = "exporting";
    refresh();
    services().diagnostics().exportConsole(safe([this](services::Result<std::string> result) {
      finished(!result ? result.error() : result->empty() ? "" : "Full session saved to " + result.value(), !result);
    }));
  }

  void finished(const std::string& message, bool failed)
  {
    action_ = "idle";
    feedback_ = message;
    failed_ = failed;
    if (feedbackTimer_)
      runtime::cancelTimer(std::exchange(feedbackTimer_, 0));
    if (!message.empty() && !failed)
      feedbackTimer_ = runtime::after(8, [this] {
        feedbackTimer_ = 0;
        feedback_.clear();
        refresh();
      });
    refresh();
  }

  template <class F> auto safe(F callback)
  {
    return [weak = std::weak_ptr<int>(alive_), callback = std::move(callback)](auto&&... args) {
      if (!weak.expired())
        callback(std::forward<decltype(args)>(args)...);
    };
  }

  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  Rml::DataModelHandle model_;
  Rml::Element *list_ = nullptr, *space_ = nullptr, *text_ = nullptr;

  console::LogView log_;
  std::vector<Row> rows_;
  size_t offset_ = 0;          // visible lines that are gone
  size_t showLine_ = kNone;    // to scroll to with the next layout
  bool following_ = true;

  bool selected_ = false;
  int64_t lineId_ = 0;
  std::string lineName_, lineTime_, lineSource_, lineSeverity_, lineText_, lineCopy_;

  std::string action_ = "idle", feedback_;
  bool failed_ = false;
  runtime::TimerId feedbackTimer_ = 0;
};

} // namespace

void registerConsolePage(Runtime& runtime)
{
  runtime.addStyle("rcss/console.rcss");
  runtime.router().add("console", [] { return std::make_unique<ConsolePage>(); });
}

} // namespace shard::ui::app
