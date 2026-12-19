// What the page tests share: the app in its shell with sample services.
#pragma once

#include "../ui_test_util.h"

#include "app/app.h"
#include "render/image_decode.h"
#include "runtime/app_entry.h"
#include "services/fake_services.h"
#include "widgets/dom.h"
#include "widgets/widgets.h"

#include <cstdio>
#include <memory>
#include <string>

namespace pagetest {

using namespace shard;
using namespace shard::ui;

inline std::string g_pictures; // folder, empty: none

inline void picture(Runtime& ui, const std::string& name)
{
  PixelImage image;
  if (g_pictures.empty())
    return;
  ui.step(0.3); // past the fade of dialogs and menus
  CHECK(ui.readPixels(image) && encodePng(g_pictures + "/" + name + ".png", image));
}

inline void run(const std::string& scenario, int width, int height, const std::function<void(Runtime&)>& test)
{
  RuntimeOptions options;
  options.offscreen = options.software = true;
  options.assets = SHARD_TEST_ASSETS;
  options.width = width;
  options.height = height;
  options.fixture = {{"scenario", scenario}};
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return;
  registerWidgets(*ui);
  registerApp(*ui);
  ui->step(0.02);
  test(*ui);
  CHECK_EQ(ui->problems(), 0);
  releaseApp();
}

inline services::FakeServices& fakes() { return dynamic_cast<services::FakeServices&>(app::services()); }

inline bool visible(Runtime& ui, const std::string& selector)
{
  const Rml::Element* e = uitest::find(ui, selector);
  return e && e->IsVisible(true);
}
inline bool has(Runtime& ui, const std::string& selector, const char* name)
{
  const Rml::Element* e = uitest::find(ui, selector);
  return e && e->HasAttribute(name);
}
// Scrolled to the middle, where no bar covers it.
inline void click(Runtime& ui, const std::string& selector)
{
  if (Rml::Element* e = uitest::find(ui, selector)) {
    e->ScrollIntoView({Rml::ScrollAlignment::Center, Rml::ScrollAlignment::Nearest, Rml::ScrollBehavior::Instant});
    ui.step(0.02);
  }
  uitest::click(ui, selector);
}
// The button of the open dialog or the item of the open menu with this text.
inline bool press(Runtime& ui, const std::string& text)
{
  Rml::ElementList list;
  for (const char* selector : {".modal .btn", ".menu__item"})
    ui.document()->QuerySelectorAll(list, selector);
  for (Rml::Element* e : list)
    if (dom::trimmed(dom::textOf(e)).starts_with(text)) {
      uitest::clickAt(ui, uitest::centre(e));
      ui.step(0.3);
      return true;
    }
  return false;
}

} // namespace pagetest
