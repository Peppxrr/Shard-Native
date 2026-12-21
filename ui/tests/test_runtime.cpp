#include "ui_test_util.h"
#include "widget_tests.h"

#include "platform/tray_menu.h"
#include "render/image_decode.h"
#include "runtime/elements/image.h"
#include "runtime/size_classes.h"
#include "widgets/gallery.h"
#include "widgets/widgets.h"

#include <RmlUi/Core/ComputedValues.h>

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>

using namespace shard::ui;
using namespace uitest;

namespace {

int g_mounted = 0, g_unmounted = 0, g_resumed = 0;
bool g_mayLeave = true;

class CountingPage final : public View {
public:
  std::string source() const override { return {}; }
  void mounted() override { ++g_mounted; }
  void unmounted() override { ++g_unmounted; }
  void resumed() override { ++g_resumed; }
  bool canLeave() override { return g_mayLeave; }
};

void testNavigation(Runtime& ui)
{
  Router& router = ui.router();
  router.add("capture", [] { return std::make_unique<CountingPage>(); });
  router.add("library", [] { return std::make_unique<CountingPage>(); }, {true});
  router.go("capture");
  CHECK_EQ(router.current(), ""); // never in the middle of the caller
  ui.step(0.02);
  CHECK_EQ(router.current(), "capture");
  CHECK_EQ(attribute(ui, "[data-shard-nav=\"capture\"]", "aria-current"), "page");

  click(ui, "[data-shard-nav=\"library\"]");
  CHECK_EQ(router.current(), "library");
  CHECK_EQ(g_mounted, 2);
  CHECK_EQ(g_unmounted, 1);
  CHECK_EQ(attribute(ui, "[data-shard-nav=\"capture\"]", "aria-current"), "");
  CHECK(ui.document()->QuerySelector("[data-shard-page=\"capture\"]") == nullptr);

  // The library is kept: hidden, not destroyed.
  router.go("gallery", {{"tab", "two"}});
  ui.step(0.02);
  CHECK_EQ(g_unmounted, 1);
  CHECK_EQ(router.view()->param("tab"), "two");
  router.back();
  ui.step(0.02);
  CHECK_EQ(router.current(), "library");
  CHECK_EQ(g_resumed, 1);

  g_mayLeave = false;
  router.go("gallery");
  ui.step(0.02);
  CHECK_EQ(router.current(), "library");
  // A refused way back is still there afterwards.
  CHECK(router.canGoBack());
  router.back();
  ui.step(0.02);
  CHECK_EQ(router.current(), "library");
  CHECK(router.canGoBack());
  g_mayLeave = true;
  router.back();
  ui.step(0.02);
  CHECK_EQ(router.current(), "capture");
  CHECK(!router.canGoBack());
}

// A page that asks first, like Settings with unsaved changes.
class AskingPage final : public View {
public:
  std::string source() const override { return {}; }
  bool mayLeave(Leaving why, std::function<void()> leave) override
  {
    asked = why;
    agree = std::move(leave);
    return false;
  }
  static inline std::optional<Leaving> asked;
  static inline std::function<void()> agree;
};

void testAskingPage(Runtime& ui)
{
  Router& router = ui.router();
  router.add("asking", [] { return std::make_unique<AskingPage>(); });
  router.go("asking", {{"section", "video"}});
  ui.step(0.02);
  router.go("gallery", {{"tab", "two"}});
  ui.step(0.02);
  CHECK(router.current() == "asking" && AskingPage::asked == View::Leaving::Page);
  AskingPage::agree();
  ui.step(0.02);
  CHECK_EQ(router.current(), "gallery"); // where the user wanted to go
  CHECK_EQ(router.view()->param("tab"), "two");
  router.back();
  ui.step(0.02);
  CHECK(router.current() == "asking" && router.view()->param("section") == "video");

  int ended = 0;
  CHECK(!router.mayQuit([&] { ++ended; }));
  CHECK(AskingPage::asked == View::Leaving::Quit && ended == 0);
  AskingPage::agree();
  ui.step(0.02);
  CHECK_EQ(ended, 1);
  router.go("gallery");
  ui.step(0.02);
  AskingPage::agree();
  ui.step(0.02);
  CHECK(router.mayQuit([&] { ++ended; }) && ended == 2);
}

void testGallery(Runtime& ui)
{
  ui.router().go("gallery");
  ui.step(0.02);
  CHECK_EQ(text(ui, "#add"), "Added 3");
  click(ui, "#add");
  CHECK_EQ(text(ui, "#add"), "Added 4");

  click(ui, "input.g-text");
  key(ui, Rml::Input::KI_END);
  type(ui, "!");
  CHECK_EQ(attribute(ui, "input.g-text", "value"), "Bound text!");
  // The search field in the bar shows the same value.
  CHECK_EQ(attribute(ui, ".g-search input", "value"), "Bound text!");

  // The window is wide, the card is not.
  CHECK_EQ(ui.document()->GetAttribute<Rml::String>("data-width", ""), "wide");
  CHECK_EQ(attribute(ui, ".g-card[data-size-container]", "data-width"), "narrow");
}

// The window moved to a monitor with twice the scale and the same size in pixels.
void testScale(Runtime& ui)
{
  Rml::Element* main = uitest::find(ui, "main.content");
  auto fontSize = [&] { return ui.document()->GetComputedValues().font_size(); };
  auto sizeClass = [&] { return main->GetAttribute<Rml::String>("data-width", ""); };
  const float font = fontSize();
  const std::string wide = sizeClass();
  ui.resize(1280, 720, 2);
  ui.step(0.02);
  // Written as var(--fs-14), which RmlUi does not compute again by itself.
  CHECK_EQ(fontSize(), font * 2);
  CHECK(sizeClass() != wide);
  CHECK_EQ(sizeClass(), std::string(shard::ui::sizeClass(shard::ui::kWidthClasses, main->GetBox().GetSize(Rml::BoxArea::Border).x / 2)));
  ui.resize(1280, 720, 1);
  ui.step(0.02);
  CHECK_EQ(fontSize(), font);
  CHECK_EQ(sizeClass(), wide);
}

void testPixels(Runtime& ui)
{
  PixelImage image;
  CHECK(ui.readPixels(image));
  CHECK_EQ(image.width, 1280);
  CHECK_EQ(image.height, 720);
  // The bottom right corner shows the page background of tokens.rcss.
  const size_t last = image.rgba.size() - 4;
  CHECK_EQ(static_cast<int>(image.rgba[last]), 0x0f);
  CHECK_EQ(static_cast<int>(image.rgba[last + 2]), 0x11);
}

void testDeviceLoss(Runtime& ui)
{
  PixelImage before, after;
  ui.step(0.02);
  ui.readPixels(before);
  ui.renderer().releaseDevice();
  CHECK(!ui.renderer().hasDevice());
  ui.step(0);
  CHECK(ui.renderer().hasDevice());
  CHECK(ui.readPixels(after));
  CHECK(before.rgba == after.rgba);
}

bool close(int a, int b, int tolerance) { return std::abs(a - b) <= tolerance; }

bool hasColour(const PixelImage& image, int x, int y, int r, int g, int b, int tolerance)
{
  if (x >= image.width || y >= image.height)
    return false;
  const uint8_t* p = image.rgba.data() + (static_cast<size_t>(y) * static_cast<size_t>(image.width) + static_cast<size_t>(x)) * 4;
  return close(p[0], r, tolerance) && close(p[1], g, tolerance) && close(p[2], b, tolerance);
}

// Left half red, right half blue.
PixelImage twoColours(int width, int height)
{
  PixelImage image{width, height, std::vector<uint8_t>(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 255)};
  for (size_t i = 0; i < image.rgba.size(); i += 4) {
    const bool left = static_cast<int>(i / 4) % width < width / 2;
    image.rgba[i] = left ? 220 : 20;
    image.rgba[i + 1] = 40;
    image.rgba[i + 2] = left ? 30 : 210;
  }
  return image;
}

std::vector<uint8_t> encodeJpeg(int width, int height)
{
  AVCodecContext* context = avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_MJPEG));
  context->width = width;
  context->height = height;
  context->time_base = {1, 25};
  context->pix_fmt = AV_PIX_FMT_YUV444P;
  context->color_range = AVCOL_RANGE_JPEG;
  context->flags |= AV_CODEC_FLAG_QSCALE;
  context->global_quality = FF_QP2LAMBDA * 2;
  AVFrame* frame = av_frame_alloc();
  AVPacket* packet = av_packet_alloc();
  std::vector<uint8_t> out;
  if (avcodec_open2(context, context->codec, nullptr) >= 0) {
    frame->format = context->pix_fmt;
    frame->width = width;
    frame->height = height;
    frame->quality = context->global_quality;
    av_frame_get_buffer(frame, 0);
    // Pure red in full-range BT.601.
    const int values[3] = {76, 85, 255};
    for (int plane = 0; plane < 3; ++plane)
      for (int y = 0; y < height; ++y)
        std::fill_n(frame->data[plane] + static_cast<ptrdiff_t>(frame->linesize[plane]) * y, width, static_cast<uint8_t>(values[plane]));
    if (avcodec_send_frame(context, frame) >= 0 && avcodec_receive_packet(context, packet) >= 0)
      out.assign(packet->data, packet->data + packet->size);
  }
  av_packet_free(&packet);
  av_frame_free(&frame);
  avcodec_free_context(&context);
  return out;
}

void testDecode(const std::filesystem::path& folder)
{
  const std::string png = (folder / "two.png").string();
  CHECK(encodePng(png, twoColours(640, 360)));
  std::ifstream in(png, std::ios::binary);
  const std::string bytes(std::istreambuf_iterator<char>(in), {});
  PixelImage image;
  CHECK(decodeImage(bytes.data(), bytes.size(), image));
  CHECK_EQ(image.width, 640);
  CHECK(image.rgba == twoColours(640, 360).rgba);
  // Covers the box with the smaller side exact, and never grows.
  CHECK(decodeImage(bytes.data(), bytes.size(), image, 160, 160));
  CHECK_EQ(image.width, 284);
  CHECK_EQ(image.height, 160);
  CHECK(hasColour(image, 10, 80, 220, 40, 30, 2));
  CHECK(hasColour(image, 270, 80, 20, 40, 210, 2));
  CHECK(decodeImage(bytes.data(), bytes.size(), image, 160, 160, ImageFit::Contain));
  CHECK_EQ(image.height, 90);
  CHECK(decodeImage(bytes.data(), bytes.size(), image, 4000, 4000));
  CHECK_EQ(image.width, 640);

  const std::vector<uint8_t> jpeg = encodeJpeg(1280, 720);
  CHECK(!jpeg.empty());
  CHECK(decodeImage(jpeg.data(), jpeg.size(), image, 320, 180));
  CHECK_EQ(image.width, 320);
  CHECK_EQ(image.height, 180);
  CHECK(hasColour(image, 160, 90, 255, 0, 0, 4));

  CHECK(!decodeImage("hello", 5, image));
  CHECK(!decodeImage(bytes.data(), 40, image));
}

void testImages(Runtime& ui, const std::filesystem::path& folder)
{
  CHECK(!ImageElement::allowedPath("two.png"));
  CHECK(!ImageElement::allowedPath("//server/share/a.png"));
#ifdef _WIN32
  CHECK(!ImageElement::allowedPath("\\\\server\\share\\a.png"));
  CHECK(!ImageElement::allowedPath("\\\\?\\C:\\a.png"));
  CHECK(!ImageElement::allowedPath("\\\\.\\pipe\\a"));
  CHECK(!ImageElement::allowedPath("C:\\a.png:stream"));
  CHECK(ImageElement::allowedPath("C:\\a.png"));
#else
  CHECK(ImageElement::allowedPath("/home/a.png"));
#endif

  const std::string path = std::filesystem::absolute(folder / "two.png").string();
  ui.router().go("capture");
  ui.step(0.02);
  Rml::Element* page = ui.document()->AppendChild(ui.document()->CreateElement("div"));
  page->SetProperty("position", "absolute");
  page->SetProperty("left", "100px");
  page->SetProperty("top", "0px");
  page->SetProperty("z-index", "10");
  page->SetInnerRML("<div style=\"overflow: auto; width: 400px; height: 300px;\">"
                    "<shard-image id=\"near\" style=\"display: block; width: 320px; height: 180px;\"/>"
                    "<div style=\"height: 5000px;\"/>"
                    "<shard-image id=\"far\" style=\"display: block; width: 100px; height: 100px;\"/>"
                    "<shard-image id=\"broken\" style=\"position: absolute; top: 0; width: 100px; height: 100px;\"/></div>");
  ui.document()->GetElementById("near")->SetAttribute("src", path);
  ui.document()->GetElementById("far")->SetAttribute("src", path);
  ui.document()->GetElementById("broken")->SetAttribute("src", path + ".missing");
  CHECK(waitFor(ui, [&] { return attribute(ui, "#near", "data-state") == "ready" && attribute(ui, "#broken", "data-state") == "failed"; }));
  CHECK_EQ(attribute(ui, "#far", "data-state"), "loading"); // not before it is needed
  CHECK_EQ(ImageElement::loadedCount(), size_t{1});

  const Rml::Vector2f at = ui.document()->GetElementById("near")->GetAbsoluteOffset(Rml::BoxArea::Border);
  PixelImage screen;
  ui.step(0.02);
  CHECK(ui.readPixels(screen));
  CHECK(hasColour(screen, static_cast<int>(at.x) + 20, static_cast<int>(at.y) + 90, 220, 40, 30, 2));
  CHECK(hasColour(screen, static_cast<int>(at.x) + 300, static_cast<int>(at.y) + 90, 20, 40, 210, 2));

  // Textures are lost with the device; the files are read again.
  ui.renderer().releaseDevice();
  CHECK(waitFor(ui, [&] {
    return ui.readPixels(screen) && hasColour(screen, static_cast<int>(at.x) + 20, static_cast<int>(at.y) + 90, 220, 40, 30, 2);
  }));

  ui.document()->GetElementById("near")->GetParentNode()->SetScrollTop(5000);
  CHECK(waitFor(ui, [&] { return attribute(ui, "#far", "data-state") == "ready"; }));
  page->GetParentNode()->RemoveChild(page);
  ui.step(0.02);
  ImageElement::trimCache();
  CHECK_EQ(ImageElement::loadedCount(), size_t{0});
}

size_t differingPixels(const PixelImage& a, const PixelImage& b)
{
  if (a.width != b.width || a.height != b.height)
    return a.rgba.size();
  size_t count = 0;
  for (size_t i = 0; i < a.rgba.size(); i += 4)
    count += std::memcmp(&a.rgba[i], &b.rgba[i], 4) != 0;
  return count;
}

void testSecondWindow(Runtime& ui)
{
  ui.router().go("capture"); // so that both pages below are new
  ui.step(0.02);
  ui.router().go("gallery");
  ui.step(1);

  int builds = 0, closes = 0;
  WindowSetup setup;
  setup.name = "second";
  setup.width = 1280;
  setup.height = 720;
  setup.build = [&](Runtime& window) {
    ++builds;
    CHECK(&Runtime::current() == &window);
    registerWidgets(window);
    registerGallery(window);
    CHECK(window.loadShell("rml/gallery-shell.rml"));
    window.router().go("gallery");
  };
  setup.closed = [&] { ++closes; };
  std::string error;
  Runtime* second = ui.openWindow(setup, error);
  CHECK(second && second != &ui && !second->isMainWindow() && &second->mainWindow() == &ui);
  if (!second)
    return;
  CHECK(&Runtime::current() == &ui);
  CHECK(ui.openWindow(setup, error) == second && builds == 1); // only one of the same name
  ui.step(1);

  // The same page in both, drawn from the same cached shadows, glyphs and icons.
  PixelImage first, other;
  for (Runtime* window : {&ui, second}) {
    moveTo(*window, {640, 700});
    find(*window, "button[loading]")->RemoveAttribute("loading"); // turns with the clock
  }
  ui.step(1);
  CHECK(ui.readPixels(first) && second->readPixels(other));
  CHECK_EQ(differingPixels(first, other), size_t{0});

  // Menus, focus, keys and pages stay in their window.
  const std::string before = text(ui, "#select .shard-select__value");
  click(*second, "#select");
  CHECK(count(*second, ".overlays .menu") == 1 && count(ui, ".overlays .menu") == 0);
  key(*second, Rml::Input::KI_DOWN);
  key(*second, Rml::Input::KI_RETURN);
  CHECK(text(*second, "#select .shard-select__value") != before);
  CHECK_EQ(text(ui, "#select .shard-select__value"), before);
  click(*second, "#dialog");
  CHECK(count(*second, ".modal") == 1 && count(ui, ".modal") == 0);
  key(*second, Rml::Input::KI_ESCAPE);
  ui.step(1);
  CHECK_EQ(count(*second, ".modal"), 0);

  // One look for all windows.
  Theme theme;
  theme.name = "two-windows";
  theme.rcss = "body { background-color: #204060; }";
  ui.setTheme(theme);
  ui.step(0.1);
  CHECK(second->readPixels(other) && hasColour(other, 1279, 719, 0x20, 0x40, 0x60, 1));
  CHECK_EQ(second->document()->GetAttribute<Rml::String>("data-theme", ""), "two-windows");
  ui.setTheme({});
  ui.step(0.1);

  // Each window measures its containers with its own scale, here a scale of 2
  // on another monitor. The main window draws first.
  second->resize(1280, 720, 2);
  ui.step(0.1);
  Rml::Element* content = find(*second, "main.content");
  const std::string half = shard::ui::sizeClass(shard::ui::kWidthClasses, content->GetBox().GetSize(Rml::BoxArea::Border).x / 2);
  CHECK_EQ(content->GetAttribute<Rml::String>("data-width", ""), half);
  content->RemoveAttribute("data-size-container");
  content->SetAttribute("data-size-container", ""); // waits for the next layout
  ui.step(0.1);
  CHECK_EQ(content->GetAttribute<Rml::String>("data-width", ""), half);
  second->resize(1280, 720, 1);
  ui.step(0.1);

  // The device stays as long as one window needs it.
  second->renderer().releaseDevice();
  CHECK(!second->renderer().hasDevice() && ui.renderer().hasDevice());
  ui.step(0.1);
  CHECK(second->renderer().hasDevice() && second->readPixels(other));

  // A task of a window that is gone runs for the main one.
  Runtime* ran = nullptr;
  {
    const Runtime::Scope scope(*second);
    runtime::after(0.5, [&] { ran = &Runtime::current(); });
  }
  second->closeWindow();
  CHECK_EQ(closes, 0); // never in the middle of the caller
  ui.step(0.1);
  CHECK_EQ(closes, 1);
  CHECK_EQ(Rml::GetNumContexts(), 1);
  ui.step(1);
  CHECK(ran == &ui);
  moveTo(ui, {640, 700});
  ui.step(1);
  CHECK(ui.readPixels(other));
  CHECK_EQ(differingPixels(first, other), size_t{0});
  CHECK(ui.openWindow(setup, error) != nullptr && builds == 2); // left open: the end of the app closes it
  ui.step(0.1);
}

// A window that stays in the tray lets go of its document.
void testUnload(Runtime& ui)
{
  Router& router = ui.router();
  router.go("capture");
  ui.step(0.02);
  router.go("gallery", {{"from", "tray"}});
  ui.step(0.02);
  moveTo(ui, {640, 700});
  find(ui, "button[loading]")->RemoveAttribute("loading");
  ui.step(1);
  PixelImage before, after;
  CHECK(ui.readPixels(before));

  const auto mayUnload = std::make_shared<bool>(false); // asked until the end of the app
  ui.onUnload([mayUnload] { return *mayUnload; });
  CHECK(!ui.unload() && ui.document());
  *mayUnload = true;
  click(ui, "#select");
  CHECK(!ui.unload()); // an open menu or dialog
  key(ui, Rml::Input::KI_ESCAPE);
  CHECK(ui.unload() && ui.unloaded() && !ui.document() && !router.view());
  CHECK_EQ(ui.context().GetNumDocuments(), 0);
  CHECK_EQ(router.current(), "gallery");

  ui.step(0.02);
  CHECK(!ui.unloaded() && router.view() && router.view()->param("from") == "tray");
  moveTo(ui, {640, 700});
  find(ui, "button[loading]")->RemoveAttribute("loading");
  ui.step(1);
  CHECK(ui.readPixels(after));
  CHECK_EQ(differingPixels(before, after), size_t{0});

  // Another page asked for meanwhile is the one that opens.
  CHECK(ui.unload());
  {
    const Runtime::Scope scope(ui);
    router.go("library");
  }
  ui.step(0.02);
  CHECK(router.current() == "library" && router.view());
  router.go("gallery");
  ui.step(0.02);
}

void testUnchangedFrames(Runtime& ui)
{
  ui.step(1);
  ui.renderer().beginFrame();
  ui.context().Render();
  CHECK(ui.renderer().endFrame(false) == FrameResult::Unchanged);
}

// RmlUi frees a shape's vertices as soon as it lets go of the shape, even in
// the middle of the frame that draws it. Turned shapes are worked on later.
void testReleasedShape(Runtime& ui)
{
  auto draw = [&](bool early, PixelImage& out) {
    Rml::Mesh mesh;
    mesh.vertices.resize(5);
    const Rml::Vector2f at[] = {{0, 0}, {200, 0}, {260, 90}, {200, 180}, {0, 180}};
    for (size_t i = 0; i < 5; ++i) {
      mesh.vertices[i].position = at[i];
      mesh.vertices[i].colour = {255, 255, 255, 255};
    }
    mesh.indices = {0, 1, 2, 0, 2, 3, 0, 3, 4};
    Rml::RenderInterface& rml = ui.renderer().rml();
    ui.renderer().beginFrame();
    const auto shape = rml.CompileGeometry(mesh.vertices, mesh.indices);
    const Rml::Matrix4f turn = Rml::Matrix4f::Translate(400, 200, 0) * Rml::Matrix4f::RotateZ(0.3f);
    rml.SetTransform(&turn);
    rml.EnableClipMask(true);
    rml.RenderToClipMask(Rml::ClipMaskOperation::Set, shape, {});
    rml.RenderGeometry(shape, {20, 20}, {});
    if (early) {
      rml.ReleaseGeometry(shape);
      mesh.vertices.assign(5, {});
      mesh.indices.assign(9, 1 << 20);
    }
    rml.EnableClipMask(false);
    rml.SetTransform(nullptr);
    CHECK(ui.renderer().endFrame(true) == FrameResult::Presented);
    if (!early)
      rml.ReleaseGeometry(shape);
    CHECK(ui.readPixels(out));
  };
  PixelImage kept, freed;
  draw(false, kept);
  draw(true, freed);
  CHECK_EQ(differingPixels(kept, freed), size_t{0});
  CHECK(hasColour(kept, 480, 300, 255, 255, 255, 1));
}

} // namespace

void testPlacement();

void testTrayMenu()
{
  namespace platform = shard::ui::platform;
  std::string done;
  platform::DesktopOptions desktop;
  desktop.open = [&] { done += 'o'; };
  desktop.toggleRecording = [&] { done += 'r'; };
  desktop.quit = [&] { done += 'q'; };
  for (const platform::TrayItem& item : platform::trayMenu(false)) {
    CHECK_EQ(item.action != nullptr, item.label != nullptr);
    platform::runTrayItem(item.id, desktop);
  }
  platform::runTrayItem(0, desktop); // closed without a choice
  CHECK_EQ(done, "orq");
  CHECK_EQ(std::string(platform::trayMenu(false)[1].label), "Start recording");
  CHECK_EQ(std::string(platform::trayMenu(true)[1].label), "Stop recording");
}

// Files edited while the app runs with --dev.
void testReload()
{
  const shardtest::TempDir folder;
  std::filesystem::copy(SHARD_TEST_ASSETS, folder.path, std::filesystem::copy_options::recursive);
  RuntimeOptions options;
  options.assets = folder.path.string();
  options.offscreen = options.software = options.dev = true;
  options.width = 1280;
  options.height = 720;
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return;
  registerWidgets(*ui);
  for (const char* sheet : {"rcss/tokens.rcss", "rcss/base.rcss", "rcss/shell.rcss"})
    ui->addStyle(sheet);
  registerGallery(*ui);
  CHECK(ui->loadShell("rml/gallery-shell.rml"));
  ui->router().go("gallery", {{"from", "test"}});
  ui->step(1);

  const auto path = [&](const char* name) { return folder.path / name; };
  const auto save = [&](const char* name, const std::string& text) {
    std::ofstream(path(name), std::ios::binary) << text;
    // Two saves within one tick of the file system's clock would look like one.
    static int later = 0;
    std::filesystem::last_write_time(path(name), std::filesystem::file_time_type::clock::now() + std::chrono::seconds(++later));
    ui->step(0.5);
    ui->step(0.1);
  };
  const std::string shell = shardtest::readFile(path("rml/gallery-shell.rml")), page = shardtest::readFile(path("rml/gallery.rml")),
                    styles = shardtest::readFile(path("rcss/shell.rcss"));
  const Rml::ElementDocument* document = ui->document();
  const Rml::Element* title = find(*ui, "h1");
  ui->step(2);
  CHECK(ui->document() == document); // nothing was saved

  // Styles: the same elements with another look.
  save("rcss/shell.rcss", styles + "\nbody { background-color: #204060; }\n");
  PixelImage image;
#ifndef SHARD_TEST_DEV
  // Packages leave --dev out.
  CHECK(ui->readPixels(image) && !hasColour(image, 2, 700, 0x20, 0x40, 0x60, 1));
  return;
#endif
  CHECK(ui->readPixels(image) && hasColour(image, 2, 700, 0x20, 0x40, 0x60, 1));
  CHECK(ui->document() == document && find(*ui, "h1") == title);

  // Pages: built again, with the same parameters.
  std::string renamed = page;
  renamed.replace(renamed.find(">Gallery<"), 9, ">Reloaded<");
  save("rml/gallery.rml", renamed);
  CHECK_EQ(text(*ui, "h1"), "Reloaded");
  CHECK(ui->router().view()->param("from") == "test");

  // A file that is missing for a moment, or half written, comes back with the
  // next save.
  std::filesystem::remove(path("rml/gallery-shell.rml"));
  save("rml/gallery.rml", page);
  save("rml/gallery-shell.rml", shell.substr(0, shell.size() / 2));
  save("rml/gallery-shell.rml", shell);
  CHECK(ui->document() && ui->router().current() == "gallery");
  CHECK_EQ(text(*ui, "h1"), "Gallery");
  CHECK(ui->router().view()->param("from") == "test");
}

// Closing the window in front takes the focus away from it, before or while
// everything is taken apart. The menus, which want to know, are gone by then.
void testEndWithFocus()
{
  struct Menus {
    WindowClient& window;
    ~Menus() { window.windowStateChanged({}); }
  };
  RuntimeOptions options;
  options.assets = SHARD_TEST_ASSETS;
  options.offscreen = options.software = true;
  options.width = options.height = 64;
  std::string error;
  auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return;
  auto& window = (WindowClient&)*ui; // a private base
  auto menus = std::make_shared<Menus>(window);
  int asked = 0, late = 0;
  ui->onPointerElsewhere([&, alive = std::weak_ptr(menus)] { ++(alive.expired() ? late : asked); });
  ui->own(std::move(menus));
  window.windowStateChanged({});
  ui->step(0.02);
  CHECK_EQ(asked, 1);
  window.windowStateChanged({});
  ui.reset();
  CHECK(asked == 1 && late == 0);
}

// What a timer looks after is gone when the window is taken apart. Posted work
// still runs then: what it holds may only be destroyed on this thread.
void testEndWithTimer()
{
  RuntimeOptions options;
  options.assets = SHARD_TEST_ASSETS;
  options.offscreen = options.software = true;
  options.width = options.height = 64;
  std::string error;
  auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return;
  int timers = 0, posted = 0;
  runtime::every(0.01, [&] { ++timers; });
  ui->step(0.02);
  CHECK_EQ(timers, 1);
  runtime::after(0, [&] { ++timers; });
  runtime::post([&] { ++posted; });
  ui.reset();
  CHECK_EQ(timers, 1);
  CHECK_EQ(posted, 1);
}

// `shard_ui_runtime_tests gl` draws with OpenGL on the graphics card.
int main(int argc, char** argv)
{
  testPlacement();
  testTrayMenu();
  testReload();
  testEndWithFocus();
  testEndWithTimer();
  RuntimeOptions options;
  options.assets = SHARD_TEST_ASSETS;
  options.offscreen = true;
  options.opengl = argc > 1 && std::string_view(argv[1]) == "gl";
  options.software = !options.opengl;
  options.width = 1280;
  options.height = 720;
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (ui) {
    std::printf("%s, %s\n", ui->renderer().stats().api.c_str(), ui->renderer().stats().adapter.c_str());
    registerWidgets(*ui);
    for (const char* sheet : {"rcss/tokens.rcss", "rcss/base.rcss", "rcss/shell.rcss"})
      ui->addStyle(sheet);
    registerGallery(*ui);
    CHECK(ui->loadShell("rml/gallery-shell.rml"));
    testNavigation(*ui);
    testAskingPage(*ui);
    testGallery(*ui);
    testScale(*ui);
    testPixels(*ui);
    testUnchangedFrames(*ui);
    testReleasedShape(*ui);
    testDeviceLoss(*ui);
    testWidgets(*ui);
    const auto folder = std::filesystem::temp_directory_path() / ("shard-ui-test-" + std::to_string(SDL_GetPerformanceCounter()));
    std::filesystem::create_directories(folder);
    testDecode(folder);
    testImages(*ui, folder);
    testUnload(*ui);
    testSecondWindow(*ui);
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
    CHECK_EQ(ui->problems(), 0);
  }
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
