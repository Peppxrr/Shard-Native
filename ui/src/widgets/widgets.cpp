#include "widgets/widgets.h"

#include "widgets/grid.h"
#include "widgets/player.h"
#include "widgets/splitter.h"
#include "widgets/toast_host.h"
#include "widgets/tooltip.h"
#include "widgets/video.h"

#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/Factory.h>

#include <optional>

namespace shard::ui {

namespace {

template <class T> void add(const char* tag)
{
  static Rml::ElementInstancerGeneric<T> instancer;
  Rml::Factory::RegisterElementInstancer(tag, &instancer);
}

struct Widgets {
  explicit Widgets(Runtime& runtime) : overlays(runtime), tooltips(overlays)
  {
    if (runtime.isMainWindow())
      toasts.emplace(overlays);
  }
  Overlays overlays;
  std::optional<ToastHost> toasts; // messages go to the main window
  Tooltips tooltips;
};

} // namespace

void registerWidgets(Runtime& runtime)
{
  add<ButtonElement>("button");
  for (const char* tag : {"shard-segmented", "shard-tabs", "shard-choices"})
    add<ChoiceElement>(tag);
  add<SelectElement>("shard-select");
  add<SwitchElement>("shard-switch");
  add<SliderElement>("shard-slider");
  add<NumberElement>("shard-number");
  add<DurationElement>("shard-duration");
  add<SearchElement>("shard-search");
  add<MeterElement>("shard-meter");
  add<KeysElement>("shard-keys");
  add<GridElement>("shard-grid");
  add<SplitterElement>("shard-splitter");
  add<VideoElement>("shard-video");
  add<PlayerElement>("shard-player");
  runtime.addStyle("rcss/components.rcss");
  runtime.addStyle("rcss/player.rcss");
  runtime.own(std::make_shared<Widgets>(runtime));
}

} // namespace shard::ui
