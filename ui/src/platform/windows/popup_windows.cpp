#include "platform/popup.h"

#include "platform/threads.h"
#include "platform/windows/win_util.h"

#include <d2d1.h>
#include <dwrite_3.h>
#include <shellscalingapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>

namespace shard::ui::platform {

namespace {

using Microsoft::WRL::ComPtr;

constexpr const wchar_t* kWindowClass = L"ShardPopup";
constexpr float kFadeIn = 120, kHold = 2200, kFadeOut = 200; // ms

// A 32-bit picture GDI and Direct2D can both use.
class Surface {
public:
  Surface(int width, int height) : width(width), height(height), dc(CreateCompatibleDC(nullptr))
  {
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    bitmap_ = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
    previous_ = SelectObject(dc, bitmap_);
  }
  ~Surface()
  {
    SelectObject(dc, previous_);
    DeleteObject(bitmap_);
    DeleteDC(dc);
  }
  Surface(const Surface&) = delete;
  Surface& operator=(const Surface&) = delete;

  const int width, height;
  const HDC dc;
  uint8_t* pixels = nullptr;

private:
  HBITMAP bitmap_ = nullptr;
  HGDIOBJ previous_ = nullptr;
};

D2D1_COLOR_F toColor(const PopupColor& color)
{
  return {color.r / 255.f, color.g / 255.f, color.b / 255.f, color.a / 255.f};
}

class Painter {
public:
  Painter(const PopupStyle& style, const std::string& fontFile, float scale) : style_(style), scale_(scale)
  {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf())) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()))))
      return;
    ComPtr<IDWriteFontCollection> fonts = loadFont(fontFile);
    std::wstring family = L"Segoe UI";
    if (fonts) {
      ComPtr<IDWriteFontFamily> first;
      ComPtr<IDWriteLocalizedStrings> names;
      wchar_t name[128] = {};
      if (SUCCEEDED(fonts->GetFontFamily(0, &first)) && SUCCEEDED(first->GetFamilyNames(&names)) &&
          SUCCEEDED(names->GetString(0, name, 128)))
        family = name;
      else
        fonts.Reset();
    }
    if (FAILED(dwrite_->CreateTextFormat(family.c_str(), fonts.Get(), DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, style.fontSize, L"", &format_)))
      return;
    format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    ComPtr<IDWriteInlineObject> dots;
    dwrite_->CreateEllipsisTrimmingSign(format_.Get(), &dots);
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    format_->SetTrimming(&trimming, dots.Get());
  }

  std::unique_ptr<Surface> draw(const PopupMessage& message) const
  {
    if (!format_)
      return nullptr;
    const std::wstring text = widen(message.text);
    const float textLeft = style_.padding + style_.symbol + style_.gap;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format_.Get(),
                                         std::max(1.f, style_.maxWidth - textLeft - style_.padding), style_.height, &layout)))
      return nullptr;
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    const float width = std::min(style_.maxWidth, textLeft + metrics.width + style_.padding);

    auto surface = std::make_unique<Surface>(static_cast<int>(std::ceil(width * scale_)),
                                             static_cast<int>(std::ceil(style_.height * scale_)));
    ComPtr<ID2D1DCRenderTarget> target;
    const auto properties =
        D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, // small, and the GPU belongs to the game
                                     D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                                     96 * scale_, 96 * scale_);
    const RECT area{0, 0, surface->width, surface->height};
    if (!surface->pixels || FAILED(d2d_->CreateDCRenderTarget(&properties, &target)) ||
        FAILED(target->BindDC(surface->dc, &area)))
      return nullptr;

    ComPtr<ID2D1SolidColorBrush> brush;
    target->CreateSolidColorBrush(toColor(style_.background), &brush);
    if (!brush)
      return nullptr;
    target->BeginDraw();
    target->Clear();
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE); // ClearType needs an opaque picture
    const D2D1_ROUNDED_RECT card{{0.5f, 0.5f, surface->width / scale_ - 0.5f, style_.height - 0.5f}, style_.radius, style_.radius};
    target->FillRoundedRectangle(card, brush.Get());
    brush->SetColor(toColor(style_.border));
    target->DrawRoundedRectangle(card, brush.Get(), 1);
    drawSymbol(*target.Get(), *brush.Get(), message.kind);
    target->SetTransform(D2D1::Matrix3x2F::Identity());
    brush->SetColor(toColor(style_.text));
    target->DrawTextLayout({textLeft, 0}, layout.Get(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    if (FAILED(target->EndDraw()))
      return nullptr;
    GdiFlush();
    return surface;
  }

private:
  ComPtr<IDWriteFontCollection> loadFont(const std::string& file) const
  {
    ComPtr<IDWriteFactory5> factory;
    ComPtr<IDWriteFontSetBuilder1> builder;
    ComPtr<IDWriteFontFile> font;
    ComPtr<IDWriteFontSet> set;
    ComPtr<IDWriteFontCollection1> collection;
    if (file.empty() || FAILED(dwrite_.As(&factory)) || FAILED(factory->CreateFontSetBuilder(&builder)) ||
        FAILED(factory->CreateFontFileReference(widen(file).c_str(), nullptr, &font)) ||
        FAILED(builder->AddFontFile(font.Get())) || FAILED(builder->CreateFontSet(&set)) ||
        FAILED(factory->CreateFontCollectionFromFontSet(set.Get(), &collection)) || !collection->GetFontFamilyCount())
      return nullptr;
    return collection;
  }

  // The app's own film, record and monitor icons, on a grid of 24.
  void drawSymbol(ID2D1RenderTarget& target, ID2D1SolidColorBrush& brush, PopupKind kind) const
  {
    const float unit = style_.symbol / 24;
    target.SetTransform(D2D1::Matrix3x2F::Scale(unit, unit) *
                        D2D1::Matrix3x2F::Translation(style_.padding, (style_.height - style_.symbol) / 2));
    const auto line = [&](float x1, float y1, float x2, float y2) { target.DrawLine({x1, y1}, {x2, y2}, &brush, 2); };
    switch (kind) {
    case PopupKind::Clip:
      brush.SetColor(toColor(style_.accent));
      target.DrawRoundedRectangle({{2, 2, 22, 22}, 2, 2}, &brush, 2);
      line(7, 2, 7, 22);
      line(17, 2, 17, 22);
      line(2, 12, 22, 12);
      for (const float y : {7.f, 17.f}) {
        line(2, y, 7, y);
        line(17, y, 22, y);
      }
      break;
    case PopupKind::Recording:
      brush.SetColor(toColor(style_.recording));
      target.FillEllipse({{12, 12}, 9, 9}, &brush);
      break;
    case PopupKind::RecordingStopped:
      brush.SetColor(toColor(style_.recording));
      target.FillRoundedRectangle({{4, 4, 20, 20}, 3, 3}, &brush);
      break;
    case PopupKind::Capture:
      brush.SetColor(toColor(style_.neutral));
      target.DrawRoundedRectangle({{2, 3, 22, 17}, 2, 2}, &brush, 2);
      line(8, 21, 16, 21);
      line(12, 17, 12, 21);
      break;
    }
  }

  PopupStyle style_;
  float scale_;
  ComPtr<ID2D1Factory> d2d_;
  ComPtr<IDWriteFactory> dwrite_;
  ComPtr<IDWriteTextFormat> format_;
};

class WindowsPopup final : public Popup {
public:
  explicit WindowsPopup(PopupOptions options)
      : options_(std::move(options)), wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr))
  {
  }

  ~WindowsPopup() override
  {
    {
      const std::lock_guard lock(mutex_);
      quit_ = true;
    }
    SetEvent(wake_.get());
    if (thread_.joinable())
      thread_.join();
  }

  // Window and thread exist only while there is something to see: a topmost
  // window can cost a fullscreen game its direct path to the display.
  void show(const PopupMessage& message) override
  {
    const std::lock_guard lock(mutex_);
    if (quit_)
      return;
    next_ = message;
    if (!std::exchange(running_, true)) {
      if (thread_.joinable())
        thread_.join(); // has said it is done, so this does not wait
      thread_ = std::thread([this] { run(); });
    } else {
      SetEvent(wake_.get());
    }
  }

  void setStyle(const PopupStyle& style) override
  {
    const std::lock_guard lock(mutex_);
    style_ = style;
  }

private:
  void run()
  {
    setThreadName("popup");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSEXW type{sizeof(type)};
    type.lpfnWndProc = DefWindowProcW;
    type.hInstance = module;
    type.lpszClassName = kWindowClass;
    RegisterClassExW(&type); // fails harmlessly the second time
    const HWND window =
        CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW |
                            (options_.topmost ? WS_EX_TOPMOST : 0),
                        kWindowClass, L"Shard", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, module, nullptr);
    while (window && showNext(window))
      ;
    if (window)
      DestroyWindow(window);
  }

  // Shows the waiting message until its time is over or another one arrives.
  // False when there was none; `running_` is off by then.
  bool showNext(HWND window)
  {
    PopupMessage message;
    PopupStyle style;
    {
      const std::lock_guard lock(mutex_);
      if (quit_ || !next_) {
        running_ = false;
        return false;
      }
      message = std::move(*next_);
      next_.reset();
      style = style_;
    }
    MONITORINFO screen{sizeof(screen)};
    const HMONITOR monitor = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    UINT dpi = 96, dpiY = 96;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi, &dpiY);
    GetMonitorInfoW(monitor, &screen);
    const float scale = static_cast<float>(dpi) / 96;
    const auto picture = Painter(style, options_.fontFile, scale).draw(message);
    if (!picture)
      return true;

    const int margin = std::lround(style.margin * scale);
    POINT position{screen.rcWork.left + margin, screen.rcWork.top + margin}, origin{};
    SIZE size{picture->width, picture->height};
    const auto update = [&](float opacity) {
      BLENDFUNCTION blend{AC_SRC_OVER, 0, static_cast<BYTE>(std::lround(opacity * 255)), AC_SRC_ALPHA};
      UpdateLayeredWindow(window, nullptr, &position, &size, picture->dc, &origin, 0, &blend, ULW_ALPHA);
    };
    const bool replacing = IsWindowVisible(window);
    const auto start = std::chrono::steady_clock::now();
    update(replacing ? 1.f : 0.f);
    // Above other topmost windows again, without taking the focus.
    SetWindowPos(window, options_.topmost ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
    for (;;) {
      const float at =
          std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
      DWORD wait = 15;
      if (at >= kHold + kFadeOut) {
        // A message that came in during the last frame must not start from a
        // window that is already gone.
        const std::lock_guard lock(mutex_);
        if (!next_)
          ShowWindow(window, SW_HIDE);
        return true;
      }
      if (at >= kHold) {
        update(1 - (at - kHold) / kFadeOut);
      } else if (at < kFadeIn && !replacing) {
        update(at / kFadeIn);
      } else {
        update(1);
        wait = static_cast<DWORD>(kHold - at) + 1;
      }
      if (MsgWaitForMultipleObjects(1, wake_.address(), FALSE, wait, QS_ALLINPUT) == WAIT_OBJECT_0)
        return true;
      for (MSG event; PeekMessageW(&event, nullptr, 0, 0, PM_REMOVE);)
        DispatchMessageW(&event);
    }
  }

  const PopupOptions options_;
  Handle wake_;
  std::mutex mutex_;
  std::optional<PopupMessage> next_;
  PopupStyle style_;
  bool running_ = false;
  bool quit_ = false;
  std::thread thread_;
};

} // namespace

std::unique_ptr<Popup> createPopup(PopupOptions options)
{
  return std::make_unique<WindowsPopup>(std::move(options));
}

media::Image drawPopup(const PopupMessage& message, const PopupStyle& style, const PopupOptions& options, float scale)
{
  media::Image image;
  if (const auto picture = Painter(style, options.fontFile, scale).draw(message)) {
    image.width = picture->width;
    image.height = picture->height;
    image.bgra.assign(picture->pixels, picture->pixels + size_t(picture->width) * picture->height * 4);
  }
  return image;
}

} // namespace shard::ui::platform
