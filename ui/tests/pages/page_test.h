// The app with the sample services, for tests of its pages.
#pragma once

#include "../ui_test_util.h"

#include "app/app.h"
#include "render/image_decode.h"
#include "runtime/app_entry.h"
#include "widgets/dom.h"
#include "widgets/widgets.h"

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace pagetest {

using namespace shard;
using namespace shard::ui;
using namespace Rml::Input;

inline std::string g_pictures; // a folder, or empty for none

inline void picture(Runtime& ui, const std::string& name)
{
  PixelImage image;
  if (!g_pictures.empty())
    CHECK(ui.readPixels(image) && encodePng(g_pictures + "/" + name + ".png", image));
}

// One run of the app. Ends with a check that nothing was logged as a problem.
class App {
public:
  App(const char* scenario, int width, int height, const char* page, float scale = 1)
  {
    RuntimeOptions options;
    options.assets = SHARD_TEST_ASSETS;
    options.offscreen = options.software = true;
    options.width = width;
    options.height = height;
    options.scale = scale;
    options.fixture = {{"scenario", scenario}};
    std::string error;
    runtime_ = Runtime::create(options, error);
    CHECK(runtime_ != nullptr);
    if (!runtime_) {
      std::printf("%s\n", error.c_str());
      std::exit(1);
    }
    registerWidgets(*runtime_);
    registerApp(*runtime_);
    runtime_->step(0.02);
    runtime_->router().go(page);
    settle();
  }
  ~App()
  {
    CHECK_EQ(runtime_->problems(), 0);
    releaseApp();
  }

  Runtime& ui() { return *runtime_; }
  // Until what was asked for has been answered and drawn.
  void settle()
  {
    for (int i = 0; i < 12; ++i)
      runtime_->step(0.02);
  }

private:
  std::unique_ptr<Runtime> runtime_;
};

inline void settle(Runtime& ui)
{
  for (int i = 0; i < 12; ++i)
    ui.step(0.02);
}

inline bool visible(Runtime& ui, const std::string& selector)
{
  const Rml::Element* e = uitest::find(ui, selector);
  return e && e->IsVisible(true);
}
inline bool disabled(Runtime& ui, const std::string& selector)
{
  const Rml::Element* e = uitest::find(ui, selector);
  return !e || e->HasAttribute("disabled");
}
// The visible text, without markup.
inline std::string shown(Runtime& ui, const std::string& selector)
{
  const Rml::Element* e = uitest::find(ui, selector);
  return e ? dom::trimmed(dom::textOf(e)) : "<missing>";
}

inline void click(Runtime& ui, const std::string& selector, int button = 0)
{
  uitest::click(ui, selector, button);
  settle(ui);
}
inline void press(Runtime& ui, KeyIdentifier key, int modifiers = 0)
{
  uitest::key(ui, key, modifiers);
  settle(ui);
}
// Over what the field holds. It needs the focus.
inline void retype(Runtime& ui, const std::string& text)
{
  uitest::key(ui, KI_A, KM_CTRL);
  if (text.empty())
    uitest::key(ui, KI_DELETE);
  uitest::type(ui, text);
  settle(ui);
}

// The item of the open menu with this label.
inline Rml::Element* menuItem(Runtime& ui, const std::string& label)
{
  Rml::ElementList items;
  ui.document()->QuerySelectorAll(items, ".menu__item");
  for (Rml::Element* item : items)
    if (dom::trimmed(dom::textOf(item->QuerySelector(".menu__label"))) == label)
      return item;
  return nullptr;
}
inline bool choose(Runtime& ui, const std::string& label)
{
  Rml::Element* item = menuItem(ui, label);
  if (!item)
    return false;
  uitest::clickAt(ui, uitest::centre(item));
  settle(ui);
  return true;
}

inline int finish(int argc, char** argv, void (*run)())
{
  if (argc > 1)
    g_pictures = argv[1];
  run();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}

} // namespace pagetest
