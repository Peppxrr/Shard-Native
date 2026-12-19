// What themes may count on for menus, from the old test-ui-popovers: they know
// the page they belong to, nothing around their button cuts them off or moves
// them, and the app decides where they are.
#include "app_tests.h"

#include "app/app.h"
#include "themes/theme_engine.h"
#include "widgets/dialog.h"
#include "widgets/dom.h"
#include "widgets/menu.h"

#include <RmlUi/Core/ComputedValues.h>

#include <cmath>

using namespace shard::ui;
using namespace uitest;
namespace In = Rml::Input;

namespace {

class PopoverPage final : public View {
public:
  std::string source() const override { return {}; }
  void mounted() override
  {
    std::string options;
    for (int i = 0; i < 4; ++i)
      options += "<option value=\"" + std::to_string(i) + "\">Choice " + std::to_string(i) + "</option>";
    std::string many;
    for (int i = 0; i < 60; ++i)
      many += "<option value=\"" + std::to_string(i) + "\">Choice " + std::to_string(i) + "</option>";
    root()->SetInnerRML("<div id=\"scroller\" style=\"position: absolute; left: 0; top: 60dp; width: 900dp; height: 700dp; overflow: auto;\"><div style=\"height: 3000dp;\">"
                        "<div id=\"host\" style=\"position: absolute; left: 160dp; top: 100dp; width: 500dp; height: 500dp;\"><div id=\"spot\" style=\"position: absolute; left: 170dp; top: 160dp;\">"
                        "<shard-select id=\"first\" value=\"0\">" + options + "</shard-select><shard-select id=\"second\" value=\"0\">" + options + "</shard-select><shard-select id=\"long\" value=\"0\">" + many +
                        "</shard-select></div></div></div></div>");
  }
};

dom::Rect menuRect(Runtime& ui)
{
  Rml::Element* menu = find(ui, ".overlays .menu");
  CHECK(menu != nullptr);
  return menu ? dom::rectOf(menu) : dom::Rect{};
}

void open(Runtime& ui, const std::string& selector)
{
  clickAt(ui, centre(find(ui, selector)));
  for (int i = 0; i < 20; ++i) // faded in
    ui.step(0.02);
  CHECK_EQ(count(ui, ".overlays .menu"), 1);
}

void escape(Runtime& ui)
{
  key(ui, In::KI_ESCAPE);
  ui.step(0.02);
}

void checkInside(Runtime& ui, const dom::Rect& menu)
{
  const Rml::Vector2i window = ui.context().GetDimensions();
  CHECK(menu.x >= 7.5f && menu.y >= 7.5f);
  CHECK(menu.right() <= static_cast<float>(window.x) - 7.5f);
  CHECK(menu.bottom() <= static_cast<float>(window.y) - 7.5f);
}

} // namespace

void themetest::testPopovers(Runtime& ui)
{
  const auto folder = std::filesystem::path(ui.options().userData) / "Themes" / "popovers";
  shardtest::writeFile(folder / "theme.css", "[data-shard-page=\"popover-test\"] { --fixture: #010203 }\n"
                                             "[data-shard-page=\"popover-test\"] [data-shard-component=\"select-menu\"] { border-color: #0a141e; color: var(--fixture) }\n"
                                             "[data-shard-page=\"games\"] [data-shard-component=\"select-menu\"] { border-color: #ff0000 }\n");
  CHECK(app::themes().show("popovers"));
  ui.router().add("popover-test", [] { return std::make_unique<PopoverPage>(); });
  ui.router().go("popover-test");
  ui.step(0.02);
  Rml::Element* host = find(ui, "#host");
  CHECK(host != nullptr);
  if (!host)
    return;

  const auto styled = [&](const std::string& css) {
    for (const char* name : {"overflow", "filter", "backdrop-filter", "opacity"})
      host->RemoveProperty(name);
    if (!css.empty())
      CHECK(host->SetProperty(css.substr(0, css.find(':')), css.substr(css.find(':') + 1)));
    ui.step(0.02);
  };
  for (const char* effect : {"", "overflow:hidden", "filter:brightness(0.95)", "backdrop-filter:blur(4px)", "opacity:0.5"}) {
    styled(effect);
    open(ui, "#first");
    const dom::Rect button = dom::rectOf(find(ui, "#first")), menu = menuRect(ui);
    checkInside(ui, menu);
    CHECK(std::abs(menu.x - button.x) < 1);
    CHECK(std::abs(menu.y - button.bottom() - 4) < 1);
    const auto& computed = find(ui, ".overlays .menu")->GetComputedValues();
    const Rml::Colourb border = computed.border_top_color(), text = computed.color();
    CHECK_EQ(static_cast<int>(border.red) * 65536 + border.green * 256 + border.blue, 0x0a141e); // the style for this page
    CHECK_EQ(static_cast<int>(text.red) * 65536 + text.green * 256 + text.blue, 0x010203);       // and its variable
    CHECK(computed.opacity() == 1);
    // What is under the mouse is the menu, not what it covers.
    Rml::Element* hit = ui.context().GetElementAtPoint({menu.x + 20, menu.y + 15});
    CHECK(hit && hit->Closest(".menu"));
    click(ui, ".menu__item:nth-child(2)");
    ui.step(0.02);
    CHECK_EQ(count(ui, ".overlays .menu"), 0);
    CHECK_EQ(focused(ui), "shard-select#first");
  }
  styled("");

  // One at a time.
  open(ui, "#first");
  CHECK_EQ(attribute(ui, "#first", "aria-expanded"), "true");
  openMenu({.anchor = find(ui, "#second")}, {{.label = "One"}});
  ui.step(0.02);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".overlays .menu"), 1);
  CHECK_EQ(attribute(ui, "#first", "aria-expanded"), "false");
  escape(ui);
  CHECK_EQ(count(ui, ".overlays .menu"), 0);

  // Above its button when there is more room, and it scrolls by itself.
  find(ui, "#spot")->SetProperty("top", "460dp");
  ui.step(0.02);
  open(ui, "#long");
  const dom::Rect above = menuRect(ui);
  checkInside(ui, above);
  CHECK(std::abs(above.bottom() + 4 - dom::rectOf(find(ui, "#long")).y) < 1.5f);
  Rml::Element* list = find(ui, ".overlays .menu");
  while (list && list->GetScrollHeight() <= list->GetClientHeight() + 1 && list->GetNumChildren())
    list = list->GetFirstChild();
  CHECK(list != nullptr);
  if (list) {
    list->SetScrollTop(120);
    ui.step(0.02);
    CHECK_EQ(count(ui, ".overlays .menu"), 1);
    CHECK(list->GetScrollTop() > 0);
  }
  // Scrolling the page takes the button away, and the menu with it.
  find(ui, "#scroller")->SetScrollTop(1500);
  ui.step(0.02);
  ui.step(0.02);
  CHECK_EQ(count(ui, ".overlays .menu"), 0);
  find(ui, "#scroller")->SetScrollTop(0);
  ui.step(0.02);
  open(ui, "#first");
  clickAt(ui, {300, 30});
  ui.step(0.02);
  CHECK_EQ(count(ui, ".overlays .menu"), 0);

  // A context menu in the corner of the window stays inside.
  const Rml::Vector2i window = ui.context().GetDimensions();
  openMenu({.anchor = host, .point = Rml::Vector2f(static_cast<float>(window.x) - 2, static_cast<float>(window.y) - 2)}, {{.label = "Context action"}, {.label = "Another action"}});
  ui.step(0.02);
  const dom::Rect corner = menuRect(ui);
  CHECK(corner.right() <= static_cast<float>(window.x) && corner.bottom() <= static_cast<float>(window.y));
  escape(ui);

  // Escape closes the menu first and the dialog after that.
  confirm({.title = "Menu inside of a dialog", .text = "Text"}, [](Answer) {});
  ui.step(0.02);
  CHECK_EQ(count(ui, "[data-shard-component=\"modal\"]"), 1);
  openMenu({.anchor = find(ui, "[data-shard-component=\"modal\"] button")}, {{.label = "One"}});
  ui.step(0.02);
  CHECK_EQ(count(ui, ".overlays .menu"), 1);
  escape(ui);
  CHECK_EQ(count(ui, ".overlays .menu"), 0);
  CHECK_EQ(count(ui, "[data-shard-component=\"modal\"]"), 1);
  escape(ui);
  CHECK_EQ(count(ui, "[data-shard-component=\"modal\"]"), 0);

  ui.router().go("capture");
  CHECK(app::themes().show("default"));
  ui.step(0.02);
}
