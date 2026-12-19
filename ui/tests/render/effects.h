// A page with everything a renderer can be asked to draw, and videos in every
// format, for comparing the renderers with each other.
#pragma once

#include "runtime/runtime.h"
#include "widgets/dom.h"
#include "widgets/video.h"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace effects {

using namespace shard;
using namespace shard::ui;

constexpr int kWidth = 1240, kHeight = 1000;

// Each box lies over stripes, so that what shines through is seen as well.
inline const char* const kStyle = R"RCSS(
body { display: block; position: absolute; left: 0; top: 0; right: 0; bottom: 0; background-color: #10151d; font-family: Inter; font-size: 13dp; color: #e8eaee; }
#all { display: block; width: 1240dp; height: 1000dp; padding: 4dp; }
.c { display: block; position: relative; float: left; width: 116dp; height: 92dp; margin: 3dp; overflow: hidden;
  decorator: linear-gradient(135deg, #2b3a55 0%, #2b3a55 20%, #7a4b2a 20%, #7a4b2a 45%, #1f6a4d 45%, #1f6a4d 70%, #55306b 70%); }
.b { display: block; position: absolute; left: 14dp; top: 12dp; width: 88dp; height: 66dp; background-color: #d8dde6; color: #16181d; border-radius: 10dp; }
.p { decorator: linear-gradient(to right, #e23b3b, #e2c23b 40%, #3bb0e2 80%, #ffffff00); background-color: transparent; }
shard-video { display: block; position: absolute; left: 0; top: 0; right: 0; bottom: 0; background-color: #000000; }
.back { border-radius: 0; left: 8.5dp; top: 8.5dp; width: 40.25dp; height: 40.75dp; background-color: #ffffff80; }
.all { display: block; position: absolute; left: 0; top: 0; right: 0; bottom: 0; }
.small { font-size: 10dp; }
)RCSS";

inline const char* const kPage = R"RML(<rml><head></head><body><div id="all">
<div class="c"><div class="b p" style="decorator: linear-gradient(30deg, #ff0000, #00ff00 30%, #0000ff)"/></div>
<div class="c"><div class="b p" style="decorator: radial-gradient(circle at 30% 40%, #ffffff, #e5a53a 40%, #e5484d00)"/></div>
<div class="c"><div class="b p" style="decorator: conic-gradient(from 45deg at 40% 60%, #5b8def, #e5484d, #46a758, #5b8def)"/></div>
<div class="c"><div class="b p" style="decorator: repeating-linear-gradient(60deg, #5b8def 0dp, #5b8def 6dp, #16181d 6dp, #16181d 11dp)"/></div>
<div class="c"><div class="b p" style="decorator: repeating-radial-gradient(circle, #5b8def 0dp, #ffffff 9dp)"/></div>
<div class="c"><div class="b p" style="decorator: repeating-conic-gradient(#e5484d 0%, #16181d 12%)"/></div>
<div class="c"><div class="b p" style="decorator: linear-gradient(#0c0e12, #14181f); border-radius: 0"/></div>
<div class="c"><div class="b p" style="decorator: linear-gradient(90deg, #000, #111 7%, #222 14%, #333 21%, #444 28%, #555 35%, #666 42%, #777 49%, #888 56%, #999 63%, #aaa 70%, #bbb 77%, #ccc 84%, #ddd 91%, #eee 96%, #fff)"/></div>
<div class="c"><div class="b p" style="filter: brightness(0.6)">brightness</div></div>
<div class="c"><div class="b p" style="filter: brightness(1.7)">brighter</div></div>
<div class="c"><div class="b p" style="filter: contrast(1.8)">contrast</div></div>
<div class="c"><div class="b p" style="filter: invert(0.8)">invert</div></div>
<div class="c"><div class="b p" style="filter: grayscale(0.9)">grayscale</div></div>
<div class="c"><div class="b p" style="filter: sepia(0.9)">sepia</div></div>
<div class="c"><div class="b p" style="filter: saturate(2.5)">saturate</div></div>
<div class="c"><div class="b p" style="filter: hue-rotate(110deg)">hue</div></div>
<div class="c"><div class="b p" style="filter: opacity(0.4)">opacity</div></div>
<div class="c"><div class="b p" style="filter: blur(0.6dp)">blur small</div></div>
<div class="c"><div class="b p" style="filter: blur(3dp)">blur</div></div>
<div class="c"><div class="b p" style="filter: blur(19dp)">blur large</div></div>
<div class="c"><div class="b" style="filter: drop-shadow(#000000c0 5dp 7dp 4dp)">shadow</div></div>
<div class="c"><div class="b" style="background-color: transparent; filter: drop-shadow(#ff3030ff 2dp 2dp 0dp)">text shadow</div></div>
<div class="c"><div class="b p" style="filter: drop-shadow(#00000080 12dp 12dp 14dp) hue-rotate(60deg) blur(1dp) opacity(0.8)">chain</div></div>
<div class="c"><div class="b p" style="filter: grayscale(0.5) drop-shadow(#ffffffff -4dp -3dp 6dp) contrast(1.2) opacity(0.9) opacity(0.9)">chain</div></div>
<div class="c"><div class="b p" style="mask-image: linear-gradient(90deg, #000000ff, #00000000)">mask</div></div>
<div class="c"><div class="b p" style="mask-image: radial-gradient(circle, #000000ff 40%, #00000000 70%); filter: brightness(1.3)">mask filter</div></div>
<div class="c"><div class="b p" style="mask-image: image(/app-icons/icon-256.png contain)">image mask</div></div>
<div class="c"><div class="b" style="background-color: #ffffff20; backdrop-filter: blur(5dp)">backdrop</div></div>
<div class="c"><div class="b" style="background-color: transparent; border-radius: 33dp; backdrop-filter: invert(1) hue-rotate(40deg)">backdrop</div></div>
<div class="c"><div class="b" style="background-color: transparent; transform: rotate(14deg); backdrop-filter: blur(8dp) brightness(1.5)">backdrop</div></div>
<div class="c"><div class="b" style="background-color: #30343c; box-shadow: #000000ff 0 6dp 14dp 0"/></div>
<div class="c"><div class="b" style="box-shadow: #e5484dff 2dp 3dp 0 4dp, #000000a0 inset 0 0 12dp 2dp"/></div>
<div class="c"><div class="b" style="border: 1px #ffffff; background-color: #202329; border-radius: 4dp 18dp 30dp 0"/></div>
<div class="c"><div class="b" style="border-width: 1dp 6dp 12dp 3dp; border-color: #e5484d #46a758 #5b8def #e5a53a; border-radius: 20dp"/></div>
<div class="c"><div class="b" style="border: 3dp #5b8def80; background-color: #20232980; border-radius: 33dp"/></div>
<div class="c"><div class="b back"/><div class="b back" style="left: 40.5dp; top: 33.25dp; background-color: #e5484dc0; border: 1dp #fff"/></div>
<div class="c"><div class="b" style="overflow: hidden; border-radius: 24dp"><div class="b p" style="left: -20dp; top: -10dp; width: 150dp; height: 120dp; border-radius: 0"/></div></div>
<div class="c"><div class="b" style="overflow: hidden; border-radius: 24dp"><div class="b" style="left: 30dp; top: 20dp; overflow: hidden; background-color: #46a758; border-radius: 30dp"><div class="b p" style="left: -10dp; top: -10dp; width: 150dp; border-radius: 0"/></div></div></div>
<div class="c"><div class="b" style="overflow: hidden; transform: rotate(-12deg); border-radius: 16dp"><div class="b p" style="left: 20dp; top: -10dp; width: 150dp; height: 120dp">clipped text</div></div></div>
<div class="c"><div class="b p" style="transform: rotate(25deg)">rotated</div></div>
<div class="c"><div class="b" style="transform: skewX(20deg) scale(0.8)">skewed</div></div>
<div class="c"><div class="b p" style="transform: perspective(200dp) rotateY(50deg)">perspective</div></div>
<div class="c"><div class="b" style="transform: rotate(8deg); box-shadow: #000000ff 0 6dp 14dp 0; border: 4dp #5b8def">rotated shadow</div></div>
<div class="c"><div class="b" style="transform: rotate(-9deg); filter: drop-shadow(#000000ff 4dp 4dp 3dp)">rotated filter</div></div>
<div class="c"><div class="all" style="opacity: 0.5"><div class="b p"/><div class="b" style="left: 40dp; top: 30dp">opacity</div></div></div>
<div class="c"><div class="all" style="filter: blur(2dp)"><div class="b p" style="filter: invert(1)"/><div class="b" style="left: 40dp; top: 30dp; filter: drop-shadow(#000 3dp 3dp 2dp)">nested</div></div></div>
<div class="c"><img src="/app-icons/icon-256.png" style="position: absolute; left: 10dp; top: 10dp; width: 72dp; height: 72dp"/></div>
<div class="c"><img src="/app-icons/icon-256.png" style="position: absolute; left: 14.5dp; top: 9.5dp; width: 33dp; height: 33dp; transform: rotate(30deg)"/><img src="/app-icons/icon-32.png" style="position: absolute; left: 50dp; top: 20dp; width: 60dp; height: 60dp; border-radius: 14dp"/></div>
<div class="c"><div class="b" style="background-color: transparent; color: #fff; font-size: 20dp; font-effect: glow(3dp #5b8def)">Glow</div></div>
<div class="c"><div class="b" style="background-color: transparent; color: #fff; font-size: 20dp; font-effect: outline(2dp #000), shadow(3dp 3dp #e5484d)">Outline</div></div>
<div class="c"><div class="b small">The quick brown fox jumps over the lazy dog. 0123456789 ÄÖÜß ,.;:!?</div></div>
<div class="c"><div class="b small" style="background-color: #16181d; color: #e8eaee; transform: translate(0.5dp, 0.25dp)">The quick brown fox jumps over the lazy dog.</div></div>
<div class="c"><shard-video id="nv12"/></div>
<div class="c"><shard-video id="nv12-full"/></div>
<div class="c"><shard-video id="nv12-601"/></div>
<div class="c"><shard-video id="p010"/></div>
<div class="c"><shard-video id="pq"/></div>
<div class="c"><shard-video id="hlg"/></div>
<div class="c"><shard-video id="bgra"/></div>
<div class="c"><div class="b" style="overflow: hidden; border-radius: 20dp"><shard-video id="clipped"/></div></div>
<div class="c"><div class="b" style="overflow: hidden; border-radius: 20dp; transform: rotate(10deg)"><shard-video id="turned"/></div></div>
<div class="c"><div class="b" style="filter: blur(2dp) opacity(0.7)"><shard-video id="blurred"/></div></div>
<div class="c"><shard-video id="blank"/></div>
</div></body></rml>)RML";

// A colourful test picture in the planes of `format`, rows padded as decoders do.
inline media::VideoFrame frame(media::FrameFormat format)
{
  constexpr int w = 322, h = 182; // not a multiple of sixteen
  const bool deep = format == media::FrameFormat::P010, bgra = format == media::FrameFormat::Bgra;
  const size_t sample = deep ? 2 : 1, stride = bgra ? w * 4 + 48 : w * sample + 30;
  auto bytes = std::make_shared<std::vector<uint8_t>>(stride * h * 2, uint8_t{200});
  auto put = [&](size_t at, double value) { // 0..1
    if (deep) {
      const int code = static_cast<int>(value * 1023.0 + 0.5) << 6;
      (*bytes)[at] = static_cast<uint8_t>(code & 255);
      (*bytes)[at + 1] = static_cast<uint8_t>(code >> 8);
    } else {
      (*bytes)[at] = static_cast<uint8_t>(value * 255.0 + 0.5);
    }
  };
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const double u = x / double(w - 1), v = y / double(h - 1);
      const double ring = 0.5 + 0.5 * std::sin(40.0 * std::hypot(u - 0.5, v - 0.5));
      const size_t row = static_cast<size_t>(y) * stride;
      if (bgra) {
        const double c[4] = {ring, v, u, 1.0};
        for (size_t i = 0; i < 4; ++i)
          put(row + static_cast<size_t>(x) * 4 + i, c[i]);
        continue;
      }
      put(row + static_cast<size_t>(x) * sample, 16 / 255.0 + 0.85 * (0.7 * u + 0.3 * ring));
      if (!(x & 1) && !(y & 1)) {
        const size_t at = (static_cast<size_t>(h) + static_cast<size_t>(y) / 2) * stride + static_cast<size_t>(x) * sample;
        put(at, 0.15 + 0.7 * v);
        put(at + sample, 0.85 - 0.7 * u * ring);
      }
    }
  media::VideoFrame out;
  static uint64_t serial = 0;
  out.serial = ++serial;
  out.width = w;
  out.height = h;
  out.format = format;
  out.planes[0] = bytes->data();
  out.planes[1] = bgra ? nullptr : bytes->data() + stride * h;
  out.strides[0] = out.strides[1] = static_cast<int>(stride);
  out.hold = bytes;
  return out;
}

// Shows the page in an offscreen runtime with registered widgets.
class Page {
public:
  explicit Page(Runtime& ui) : ui_(ui)
  {
    Theme theme;
    theme.rcss = kStyle;
    theme.shell = kPage;
    ui.setTheme(theme);
    missing_ = !ui.loadShell("effects.rml"); // the theme's takes its place
    ui.step(0.02);
    using Format = media::FrameFormat;
    show("nv12", frame(Format::Nv12));
    show("nv12-full", frame(Format::Nv12)).fullRange = true;
    show("nv12-601", frame(Format::Nv12)).matrix = media::FrameMatrix::Bt601;
    show("p010", frame(Format::P010)).matrix = media::FrameMatrix::Bt2020;
    for (const char* id : {"pq", "hlg"}) {
      media::VideoFrame& f = show(id, frame(Format::P010));
      f.matrix = media::FrameMatrix::Bt2020;
      f.transfer = id[0] == 'p' ? media::FrameTransfer::Pq : media::FrameTransfer::Hlg;
    }
    show("bgra", frame(Format::Bgra));
    show("clipped", frame(Format::Nv12));
    show("turned", frame(Format::Bgra));
    show("blurred", frame(Format::Nv12));
    show("blank", {}).blank = true;
    for (auto& [id, picture, surface] : videos_) {
      surface->set(picture);
      if (auto* element = dynamic_cast<VideoElement*>(ui.document()->GetElementById(id)))
        element->setSurface(surface.get());
      else
        missing_ = true;
    }
    ui.requestFrame();
    ui.step(0.02);
  }
  ~Page()
  {
    for (auto& [id, picture, surface] : videos_)
      if (auto* element = dynamic_cast<VideoElement*>(ui_.document()->GetElementById(id)))
        element->setSurface(nullptr);
  }
  bool complete() const { return !missing_; }

private:
  struct Video {
    std::string id;
    media::VideoFrame picture;
    std::unique_ptr<VideoSurface> surface;
  };
  media::VideoFrame& show(const char* id, media::VideoFrame picture)
  {
    videos_.push_back({id, std::move(picture), std::make_unique<VideoSurface>()});
    return videos_.back().picture;
  }

  Runtime& ui_;
  std::vector<Video> videos_;
  bool missing_ = false;
};

} // namespace effects
