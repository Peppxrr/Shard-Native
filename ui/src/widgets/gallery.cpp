#include "widgets/gallery.h"

#include "widgets/grid.h"
#include "widgets/widgets.h"

#include <chrono>

namespace shard::ui {

namespace {

class GalleryDialog final : public DialogView {
public:
  std::string source() const override { return "rml/gallery-dialog.rml"; }
  void mounted() override
  {
    on("#gallery-add", "click", [this](Rml::Event&) {
      if (!finishFields(root()))
        return;
      toast("Added " + find("#gallery-name")->GetAttribute<Rml::String>("value", ""), ToastKind::Ok);
      close();
    });
  }
};

// 10,000 made up clips over a few hundred days, newest first.
class ClipSource final : public GridSource {
public:
  ClipSource()
  {
    using namespace std::chrono;
    static const char* const kWeekdays[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    static const char* const kMonths[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
    unsigned seed = 7;
    const sys_days today = 2026y / December / 17;
    for (size_t total = 0, day = 0; total < kCount; ++day) {
      seed = seed * 1103515245u + 12345u;
      const size_t count = std::min<size_t>(1 + (seed >> 16) % 60, kCount - total);
      const year_month_day date{today - days{static_cast<int>(day + (seed >> 8) % 2)}};
      const weekday wd{sys_days{date}};
      sections_.push_back({std::string(kWeekdays[wd.c_encoding()]) + ", " + std::to_string(static_cast<unsigned>(date.day())) + " " +
                               kMonths[static_cast<unsigned>(date.month()) - 1],
                           count});
      total += count;
    }
  }
  size_t size() const override { return kCount; }
  std::vector<GridSection> sections() const override { return sections_; }
  void create(Rml::Element* cell) override
  {
    Rml::Element* tile = dom::add(cell, "div", "g-tile");
    dom::add(tile, "div", "g-tile__thumb");
    dom::add(tile, "span", "g-tile__title");
    dom::add(tile, "span", "g-tile__meta");
  }
  void fill(Rml::Element* cell, size_t index) override
  {
    static const char* const kGames[] = {"Hollow Meridian", "Pixel Golf 2", "Koi", "Ironwake Online", "Chronicles of the Drowned Cartographer", "Desktop"};
    Rml::Element* tile = cell->GetChild(0);
    const auto hue = static_cast<float>((index * 37) % 360);
    tile->GetChild(0)->SetProperty(Rml::PropertyId::BackgroundColor, Rml::Property(colour(hue), Rml::Unit::COLOUR));
    dom::setText(tile->GetChild(1), std::string(kGames[index % 6]) + " #" + std::to_string(index + 1));
    const size_t seconds = 5 + (index * 53) % 600;
    dom::setText(tile->GetChild(2), std::to_string(seconds / 60) + ":" + (seconds % 60 < 10 ? "0" : "") + std::to_string(seconds % 60) + " · " +
                                        std::to_string(20 + (index * 7) % 900) + " MB");
  }
  std::string title(size_t index) const { return "#" + std::to_string(index + 1); }

private:
  static constexpr size_t kCount = 10000;
  // A muted colour of that hue.
  static Rml::Colourb colour(float hue)
  {
    const float h = hue / 60, c = 0.35f, x = c * (1 - std::abs(std::fmod(h, 2.f) - 1)), m = 0.2f;
    float r = 0, g = 0, b = 0;
    (h < 1 ? (r = c, g = x) : h < 2 ? (r = x, g = c) : h < 3 ? (g = c, b = x) : h < 4 ? (g = x, b = c) : h < 5 ? (r = x, b = c) : (r = c, b = x));
    const auto byte = [m](float v) { return static_cast<Rml::byte>((v + m) * 255); };
    return Rml::Colourb(byte(r), byte(g), byte(b), 255);
  }
  std::vector<GridSection> sections_;
};

class GalleryPage final : public View {
public:
  std::string source() const override { return "rml/gallery.rml"; }
  void bind() override
  {
    auto data = model("gallery");
    data.RegisterArray<std::vector<int>>();
    data.Bind("count", &count_);
    data.Bind("filter", &filter_);
    data.Bind("tab", &tab_);
    data.Bind("choice", &choice_);
    data.Bind("source", &source_);
    data.Bind("seconds", &seconds_);
    data.Bind("presets", &presets_);
    data.Bind("volume", &volume_);
    data.Bind("memory", &memory_);
    data.Bind("on", &on_);
    data.Bind("loading", &loading_);
    data.Bind("items", &items_);
    data.BindEventCallback("add", [this](Rml::DataModelHandle handle, Rml::Event&, const Rml::VariantList&) {
      ++count_;
      handle.DirtyVariable("count");
    });
    handle_ = data.GetModelHandle();
  }
  void mounted() override
  {
    on("#load", "click", [this](Rml::Event&) {
      setLoading(true);
      runtime::cancelTimer(timer_);
      timer_ = runtime::after(1.5, [this] { setLoading(false); });
    });
    on("#more", "click", [this](Rml::Event& event) { openMenu({.anchor = event.GetCurrentElement(), .align = Align::End}, items()); });
    on("#split", "click", [](Rml::Event& event) {
      std::vector<MenuItem> lengths;
      for (const char* label : {"30 seconds", "1 minute", "2 minutes", "5 minutes"})
        lengths.push_back({.label = label, .checked = label[0] == '1'});
      openMenu({.anchor = event.GetCurrentElement(), .align = Align::End}, std::move(lengths));
    });
    on(root(), "contextmenu", [this](Rml::Event& event) { openContextMenu(event, items()); });
    on("#dialog", "click", [this](Rml::Event&) { showDialog(); });
    on("#confirm", "click", [this](Rml::Event&) { askDelete(); });
    on("#unsaved", "click", [this](Rml::Event&) {
      confirm({.title = "Unsaved changes", .text = "Save the changes to your settings before you leave?", .confirm = "Save changes", .alternative = "Discard changes", .owner = root()},
              [](Answer answer) { toast(answer == Answer::Confirm ? "Saved" : answer == Answer::Alternative ? "Discarded" : "Cancelled"); });
    });
    on("#toast", "click", [](Rml::Event&) { showToasts(); });
    if (GridElement* grid = GridElement::from(find("#grid"))) {
      grid->setSource(&clips_);
      on(grid, "activate", [this](Rml::Event& event) { toast("Open " + clips_.title(static_cast<size_t>(event.GetParameter<int>("index", 0)))); });
    }
    shortcut("Ctrl+S", [] { toast("Ctrl+S", ToastKind::Ok); });
    paramsChanged();
  }
  void unmounted() override { runtime::cancelTimer(timer_); }

  // shard --route gallery?open=menu shows one of the floating things at once.
  void paramsChanged() override
  {
    if (const std::string tab = param("tab"); !tab.empty()) {
      tab_ = tab;
      handle_.DirtyVariable("tab");
    }
    const std::string what = param("open");
    if (what.empty())
      return;
    // Once it has been laid out.
    runtime::after(0.05, [self = ElementRef(root()), this, what] {
      if (!self)
        return;
      if (what == "dialog")
        showDialog();
      else if (what == "confirm")
        askDelete();
      else if (what == "toasts")
        showToasts();
      else if (Rml::Element* element = find("#" + what))
        element->Click();
    });
  }

private:
  static std::vector<MenuItem> items()
  {
    return {
        {.label = "Open", .icon = "play", .shortcut = "Enter"},
        {.label = "Rename", .icon = "pencil", .shortcut = "F2"},
        {.label = "Copy file", .icon = "copy", .shortcut = "Ctrl+C"},
        {.label = "Show in folder", .icon = "folder", .disabled = true},
        MenuItem::line(),
        {.label = "Delete", .icon = "trash-2", .shortcut = "Del", .danger = true, .action = [] { toast("Moved to the trash", ToastKind::Ok, {"Undo", {}}); }},
    };
  }
  static void showToasts()
  {
    toast("The editor is still saving the last change.");
    toast("Clip saved", ToastKind::Ok, {"Show", {}});
    toast("Shard could not save the clip: the disk is full.", ToastKind::Error);
  }
  void showDialog() { openDialog({.title = "Add game", .subtitle = "Shard captures it whenever it runs.", .owner = root()}, std::make_unique<GalleryDialog>()); }
  void askDelete()
  {
    confirm({.title = "Delete 3 clips?", .text = "They go to the recycle bin.", .confirm = "Delete", .danger = true, .owner = root()},
            [this](Answer answer) { find("#confirm")->SetAttribute("data-answer", answer == Answer::Confirm ? "yes" : "no"); });
  }
  void setLoading(bool loading)
  {
    loading_ = loading;
    handle_.DirtyVariable("loading");
  }

  int count_ = 3, seconds_ = 60, memory_ = 2048;
  std::vector<int> presets_ = {30, 60, 120, 300};
  float volume_ = 40;
  bool on_ = true, loading_ = false;
  Rml::String filter_ = "Bound text", tab_ = "all", choice_ = "new", source_ = "auto";
  Rml::String items_ = "10,000";
  ClipSource clips_;
  Rml::DataModelHandle handle_;
  runtime::TimerId timer_ = 0;
};

} // namespace

void registerGallery(Runtime& runtime)
{
  runtime.addStyle("rcss/gallery.rcss");
  runtime.router().add("gallery", [] { return std::make_unique<GalleryPage>(); });
}

} // namespace shard::ui
