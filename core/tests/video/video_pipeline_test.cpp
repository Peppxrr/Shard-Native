// VideoPipeline, the compositor's colour and geometry, and VideoEncoder, run on
// the machine's GPU with synthetic sources.
#undef NDEBUG
#include "compositor/color_levels.h"
#include "compositor/video_pipeline.h"
#include "encode/surface_input.h"
#include "encode/video_encoder.h"
#include "gpu/windows/d3d11_device.h"
#include "log.h"
#include "media/clock.h"
#include "platform/platform.h"

#include <wrl/client.h>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
}

using namespace shard;
using Microsoft::WRL::ComPtr;

namespace {

int failures = 0;
#define CHECK(condition)                                                      \
  do {                                                                        \
    if (!(condition)) {                                                       \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);        \
      ++failures;                                                             \
    }                                                                         \
  } while (0)

struct Rgb {
  float r, g, b;
};

// One flat colour per quadrant of a texture in any supported format.
class QuadrantSource final : public VideoSource {
public:
  QuadrantSource(gpu::Device& device, DXGI_FORMAT format, uint32_t width, uint32_t height, const Rgb (&colors)[4],
                 gpu::ColorSpace space = gpu::ColorSpace::Srgb, bool flip = false)
      : width_(width), height_(height), space_(space), flip_(flip)
  {
    const size_t pixelSize = format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
    std::vector<uint8_t> pixels(pixelSize * width * height);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        const Rgb color = colors[(y >= height / 2 ? 2 : 0) + (x >= width / 2 ? 1 : 0)];
        uint8_t* at = pixels.data() + pixelSize * (size_t(flip ? height - 1 - y : y) * width + x);
        if (format == DXGI_FORMAT_B8G8R8A8_UNORM) {
          const auto byte = [](float v) { return uint8_t(std::lround(std::clamp(v, 0.f, 1.f) * 255)); };
          at[0] = byte(color.b), at[1] = byte(color.g), at[2] = byte(color.r), at[3] = 0; // alpha must be ignored
        } else if (format == DXGI_FORMAT_R10G10B10A2_UNORM) {
          const auto ten = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.f, 1.f) * 1023)); };
          const uint32_t packed = ten(color.r) | ten(color.g) << 10 | ten(color.b) << 20;
          std::memcpy(at, &packed, 4);
        } else {
          const uint16_t half[4] = {toHalf(color.r), toHalf(color.g), toHalf(color.b), toHalf(1)};
          std::memcpy(at, half, 8);
        }
      }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), UINT(pixelSize * width), 0};
    ComPtr<ID3D11Texture2D> texture;
    auto* d3d = gpu::d3d11(device).device();
    assert(SUCCEEDED(d3d->CreateTexture2D(&desc, &data, &texture)));
    assert(SUCCEEDED(d3d->CreateShaderResourceView(texture.Get(), nullptr, &view_)));
  }

  CaptureSize size() const override { return {width_, height_}; }
  void renderTick(int64_t) override { ++ticks_; }
  bool acquire(SourceFrame& frame) override
  {
    frame = {};
    frame.texture.handle = view_.Get();
    frame.width = width_;
    frame.height = height_;
    frame.colorSpace = space_;
    frame.flipY = flip_;
    frame.serial = ticks_;
    return true;
  }
  void releaseGpu() override { released = true; }
  bool released = false;

private:
  static uint16_t toHalf(float value)
  {
    if (value <= 0)
      return 0;
    int exponent = 0;
    const float mantissa = std::frexp(value, &exponent); // [0.5, 1)
    return uint16_t(((exponent + 14) << 10) + std::lround((mantissa * 2 - 1) * 1024));
  }

  uint32_t width_, height_;
  gpu::ColorSpace space_;
  bool flip_;
  uint64_t ticks_ = 0;
  ComPtr<ID3D11ShaderResourceView> view_;
};

struct Nv12 {
  int width = 0, height = 0;
  std::vector<uint8_t> y, uv;
};

// Takes exactly one composed frame off the pipeline, unencoded.
class Grabber final : public FrameConsumer {
public:
  Grabber(gpu::Device& device, int width, int height)
  {
    std::string error;
    input_ = SurfaceInput::create(device, SurfaceInput::Mode::Readback, width, height, error);
    assert(input_);
  }
  bool acquireSurface(RenderTarget& target) override { return !done_.load() && input_->acquire(target); }
  void surfaceDrawn() override { input_->drawn(); }
  void submitSurface(int64_t) override
  {
    ticket_ = input_->take();
    done_.store(true);
  }
  Nv12 wait()
  {
    for (int i = 0; i < 400 && !done_.load(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(done_.load());
    std::atomic<bool> cancelled{false};
    AVFrame* frame = input_->frame(ticket_, cancelled);
    assert(frame);
    Nv12 out;
    out.width = frame->width;
    out.height = frame->height;
    for (int y = 0; y < out.height; ++y)
      out.y.insert(out.y.end(), frame->data[0] + y * frame->linesize[0], frame->data[0] + y * frame->linesize[0] + out.width);
    for (int y = 0; y < out.height / 2; ++y)
      out.uv.insert(out.uv.end(), frame->data[1] + y * frame->linesize[1],
                    frame->data[1] + y * frame->linesize[1] + out.width);
    av_frame_free(&frame);
    return out;
  }

private:
  std::unique_ptr<SurfaceInput> input_;
  SurfaceInput::Ticket ticket_;
  std::atomic<bool> done_{false};
};

struct Yuv {
  double y, u, v;
};

Yuv limited709(Rgb c)
{
  const double luma = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
  return {16 + 219 * luma, 128 + 224 * (c.b - luma) / 1.8556, 128 + 224 * (c.r - luma) / 1.5748};
}

bool matches(const Nv12& frame, int x, int y, Rgb color, double tolerance = 1.6)
{
  const Yuv want = limited709(color);
  const double gotY = frame.y[size_t(y) * frame.width + x];
  const double gotU = frame.uv[size_t(y / 2) * frame.width + (x & ~1)];
  const double gotV = frame.uv[size_t(y / 2) * frame.width + (x & ~1) + 1];
  const bool ok = std::fabs(gotY - want.y) <= tolerance && std::fabs(gotU - want.u) <= tolerance &&
                  std::fabs(gotV - want.v) <= tolerance;
  if (!ok)
    std::printf("  at %d,%d want %.1f %.1f %.1f got %.0f %.0f %.0f\n", x, y, want.y, want.u, want.v, gotY, gotU, gotV);
  return ok;
}

bool black(const Nv12& frame, int x, int y) { return matches(frame, x, y, {0, 0, 0}); }

// The old app's HDR to SDR curve (OBS color.effect), computed independently.
double srgbEncode(double v)
{
  v = std::clamp(v, 0.0, 1.0);
  return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
}
double srgbDecode(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }
double reinhard(double v) { return srgbDecode(std::pow(v / (v + 1), 1 / 2.4)); }
// A neutral colour is unchanged by the Rec.709/Rec.2020 matrices.
float tonemappedGrey(double nits) { return float(srgbEncode(reinhard(nits / kSdrWhiteLevelNits))); }
double pqEncode(double nits)
{
  const double p = std::pow(nits / 10000, 0.1593017578);
  return std::pow((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), 78.84375);
}

constexpr Rgb kRed{1, 0, 0}, kGreen{0, 1, 0}, kBlue{0, 0, 1}, kWhite{1, 1, 1}, kGrey{0.5f, 0.5f, 0.5f};

void testColorsAndGeometry(gpu::Device& device)
{
  VideoPipeline pipeline;
  std::string error;
  const CaptureSize canvas{1280, 720};
  assert(pipeline.start(device, {canvas, canvas, 60}, error));
  const auto grab = [&](CaptureSize output, CaptureSize on) {
    pipeline.setFormat({on, output, 60});
    Grabber grabber(device, int(output.width), int(output.height));
    pipeline.setConsumer(&grabber);
    const Nv12 frame = grabber.wait();
    pipeline.setConsumer(nullptr);
    return frame;
  };
  const auto quadrants = [](const Nv12& f, const Rgb (&c)[4], double tolerance = 1.6) {
    const int w = f.width, h = f.height;
    return matches(f, w / 4, h / 4, c[0], tolerance) && matches(f, 3 * w / 4, h / 4, c[1], tolerance) &&
           matches(f, w / 4, 3 * h / 4, c[2], tolerance) && matches(f, 3 * w / 4, 3 * h / 4, c[3], tolerance);
  };
  const Rgb primaries[4] = {kRed, kGreen, kBlue, kWhite};

  // Nothing to show is black, not garbage.
  CHECK(black(grab(canvas, canvas), 640, 360));

  Scene& scene = pipeline.scene();
  auto base = std::make_shared<QuadrantSource>(device, DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720, primaries);
  const auto baseLayer = scene.add(base);
  CHECK(quadrants(grab(canvas, canvas), primaries));       // straight to NV12
  CHECK(quadrants(grab({640, 360}, canvas), primaries));   // scaled by 2
  CHECK(quadrants(grab({426, 240}, canvas), primaries));   // multi-tap
  CHECK(quadrants(grab({1920, 1080}, {1920, 1080}), primaries));

  // Drawn through the canvas because another layer is on top, with exact edges.
  const Rgb greys[4] = {kGrey, kGrey, kGrey, kGrey};
  auto inset = std::make_shared<QuadrantSource>(device, DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, greys);
  const auto insetLayer = scene.add(inset);
  scene.setTransform(insetLayer, {}, {600, 320, 80, 80});
  Nv12 composed = grab(canvas, canvas);
  CHECK(quadrants(composed, primaries));
  CHECK(matches(composed, 640, 360, kGrey) && matches(composed, 602, 322, kGrey) && matches(composed, 676, 396, kGrey));
  CHECK(matches(composed, 590, 310, kRed) && matches(composed, 690, 410, kWhite));
  // A covered layer is invisible, order decides, hidden and unrendered layers vanish.
  scene.moveToTop(baseLayer);
  CHECK(matches(grab(canvas, canvas), 620, 340, kRed));
  scene.setRendered(baseLayer, false);
  CHECK(black(grab(canvas, canvas), 100, 100));
  scene.setVisible(insetLayer, false);
  CHECK(black(grab(canvas, canvas), 640, 360));
  scene.remove(insetLayer);
  CHECK(inset->released);
  scene.setRendered(baseLayer, true);

  // Crop: only the right half remains, stretched over the canvas by its rect.
  scene.setTransform(baseLayer, {640, 0, 0, 0}, {0, 0, 1280, 720});
  const Nv12 cropped = grab(canvas, canvas);
  CHECK(matches(cropped, 4, 100, kGreen) && matches(cropped, 1275, 100, kGreen) && matches(cropped, 4, 600, kWhite));
  scene.remove(baseLayer);

  // 4:3 in 16:9 is pillarboxed, never cropped or stretched.
  const auto narrow = scene.add(std::make_shared<QuadrantSource>(device, DXGI_FORMAT_B8G8R8A8_UNORM, 960, 720, primaries));
  const Nv12 boxed = grab(canvas, canvas);
  CHECK(black(boxed, 80, 360) && black(boxed, 1200, 360) && matches(boxed, 170, 20, kRed) && matches(boxed, 1110, 700, kWhite));
  scene.remove(narrow);

  // Bottom-up textures (OpenGL hook).
  const auto flipped = scene.add(std::make_shared<QuadrantSource>(device, DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720, primaries,
                                                                  gpu::ColorSpace::Srgb, true));
  CHECK(quadrants(grab(canvas, canvas), primaries));
  scene.setTransform(flipped, {0, 360, 0, 0}, {0, 0, 1280, 720}); // crop stays in picture coordinates
  CHECK(matches(grab(canvas, canvas), 100, 100, kBlue));
  scene.remove(flipped);

  // 10-bit sRGB, scRGB and HDR10.
  const auto ten = scene.add(std::make_shared<QuadrantSource>(device, DXGI_FORMAT_R10G10B10A2_UNORM, 1280, 720, primaries));
  CHECK(quadrants(grab(canvas, canvas), primaries));
  scene.remove(ten);
  const double nits[4] = {0, 80, 300, 1000};
  Rgb linear[4], pq[4], expected[4];
  for (int i = 0; i < 4; ++i) {
    const float scrgb = float(nits[i] / kScrgbUnitNits), code = float(nits[i] > 0 ? pqEncode(nits[i]) : 0);
    linear[i] = {scrgb, scrgb, scrgb};
    pq[i] = {code, code, code};
    const float grey = tonemappedGrey(nits[i]);
    expected[i] = {grey, grey, grey};
  }
  const auto scrgb = scene.add(std::make_shared<QuadrantSource>(device, DXGI_FORMAT_R16G16B16A16_FLOAT, 1280, 720, linear,
                                                                gpu::ColorSpace::Scrgb));
  CHECK(quadrants(grab(canvas, canvas), expected, 2.0));
  scene.remove(scrgb);
  const auto hdr10 = scene.add(std::make_shared<QuadrantSource>(device, DXGI_FORMAT_R10G10B10A2_UNORM, 1280, 720, pq,
                                                                gpu::ColorSpace::Hdr10Pq));
  CHECK(quadrants(grab(canvas, canvas), expected, 2.0));
  scene.remove(hdr10);
  pipeline.stop();
}

class ProbeObserver final : public FrameObserver {
public:
  bool due(int64_t) override { return !got.load(); }
  void onFrame(Compositor& compositor, int64_t) override
  {
    // The idle cadence leaves the GPU 100 ms for each copy, so every read must
    // succeed at once: a health check that misses samples calls a live capture
    // dead.
    if (queued_) {
      if (compositor.readProbe(0, [&](const uint8_t* p, uint32_t stride) {
            const uint8_t* at = p + stride * 9 + 4 * 16; // top-left quadrant
            red = at[0] > 250 && at[1] < 5 && at[2] < 5;
          }))
        ++reads;
      else
        ++misses;
      got.store(reads + misses >= 5);
    }
    queued_ = compositor.probeCanvas(0);
  }
  std::atomic<bool> got{false};
  bool red = false;
  int reads = 0, misses = 0;

private:
  bool queued_ = false;
};

void testProbes(gpu::Device& device)
{
  VideoPipeline pipeline;
  std::string error;
  assert(pipeline.start(device, {{1280, 720}, {1280, 720}, 60}, error));
  const Rgb primaries[4] = {kRed, kGreen, kBlue, kWhite};
  pipeline.scene().add(std::make_shared<QuadrantSource>(device, DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 720, primaries));
  ProbeObserver observer;
  pipeline.setObserver(&observer); // without any encoder attached
  for (int i = 0; i < 100 && !observer.got.load(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  pipeline.setObserver(nullptr);
  CHECK(observer.got.load() && observer.red && observer.misses == 0);
  CHECK(pipeline.counters().ticks == 0); // probing alone is not output
  pipeline.stop();
}

struct Recording {
  std::vector<EncodedPacket> packets;
  std::string failure;
  VideoStreamInfo stream;
  VideoPipeline::Counters counters;
  bool zeroCopy = false;
};

bool timestampsValid(const Recording& r)
{
  for (size_t i = 0; i < r.packets.size(); ++i) {
    const auto& p = r.packets[i];
    if (p.dts > p.pts || (i && p.dts <= r.packets[i - 1].dts)) {
      std::printf("  packet %zu pts %lld dts %lld\n", i, (long long)p.pts, (long long)p.dts);
      return false;
    }
  }
  return true;
}

// Decode everything and return the number of pictures and the last one's centre
// luma of the top-left quadrant.
int decodedFrames(const Recording& r, double* cornerLuma = nullptr)
{
  const AVCodec* codec = avcodec_find_decoder_by_name(r.stream.codec == "av1" ? "libdav1d" : r.stream.codec.c_str());
  if (!codec)
    return -1;
  AVCodecContext* context = avcodec_alloc_context3(codec);
  context->extradata = static_cast<uint8_t*>(av_mallocz(r.stream.extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
  std::memcpy(context->extradata, r.stream.extradata.data(), r.stream.extradata.size());
  context->extradata_size = int(r.stream.extradata.size());
  int frames = 0;
  if (avcodec_open2(context, codec, nullptr) >= 0) {
    AVFrame* frame = av_frame_alloc();
    const auto drain = [&] {
      while (avcodec_receive_frame(context, frame) >= 0) {
        ++frames;
        if (cornerLuma)
          *cornerLuma = frame->data[0][(frame->height / 4) * frame->linesize[0] + frame->width / 4];
      }
    };
    for (const auto& p : r.packets) {
      AVPacket* packet = av_packet_alloc();
      av_new_packet(packet, int(p.buffer.size));
      std::memcpy(packet->data, p.buffer.data.get(), p.buffer.size);
      packet->pts = p.pts;
      packet->dts = p.dts;
      if (avcodec_send_packet(context, packet) < 0)
        frames = -1000000;
      av_packet_free(&packet);
      drain();
    }
    avcodec_send_packet(context, nullptr);
    drain();
    av_frame_free(&frame);
  }
  avcodec_free_context(&context);
  return frames;
}

// Wraps an encoder so a test can refuse surfaces for a while, like a saturated
// GPU does.
class StallingConsumer final : public FrameConsumer {
public:
  explicit StallingConsumer(FrameConsumer& target) : target_(target) {}
  bool acquireSurface(RenderTarget& target) override { return !stalled.load() && target_.acquireSurface(target); }
  void surfaceDrawn() override { target_.surfaceDrawn(); }
  void submitSurface(int64_t tick) override { target_.submitSurface(tick); }
  std::atomic<bool> stalled{false};

private:
  FrameConsumer& target_;
};

bool record(gpu::Device& device, const EncoderCatalogEntry& entry, Recording& out, int width, int height, int ms,
            int stallMs, std::string& error)
{
  VideoPipeline pipeline;
  const CaptureSize size{uint32_t(width), uint32_t(height)};
  assert(pipeline.start(device, {size, size, 60}, error));
  const Rgb colors[4] = {kRed, kGreen, kBlue, kWhite};
  pipeline.scene().add(std::make_shared<QuadrantSource>(device, DXGI_FORMAT_B8G8R8A8_UNORM, size.width, size.height, colors));
  VideoEncodeSettings settings;
  settings.width = width;
  settings.height = height;
  auto encoder = VideoEncoder::open(device, entry, settings, error);
  if (!encoder)
    return false;
  out.stream = encoder->stream();
  out.zeroCopy = encoder->zeroCopy();
  std::mutex mutex;
  encoder->start(
      [&](const EncodedPacket& packet) {
        std::lock_guard<std::mutex> lock(mutex);
        out.packets.push_back(packet);
      },
      [&](const std::string& message) { out.failure = message; });
  StallingConsumer consumer(*encoder);
  pipeline.setConsumer(&consumer);
  const auto wait = [](int duration) { std::this_thread::sleep_for(std::chrono::milliseconds(duration)); };
  wait(ms / 2);
  if (stallMs) {
    consumer.stalled.store(true);
    wait(stallMs);
    consumer.stalled.store(false);
    encoder->requestKeyframe();
  }
  wait(ms / 2);
  out.counters = pipeline.counters();
  const int64_t end = mediaNowUs();
  // Keep feeding until everything from before `end` came out, as EncodeHub does.
  for (int i = 0; i < 300; ++i) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!out.packets.empty() && out.packets.back().dtsUs >= end)
        break;
    }
    wait(5);
  }
  std::printf("  latency %lld ms\n", (long long)((mediaNowUs() - end) / 1000));
  pipeline.setConsumer(nullptr);
  encoder->stop();
  pipeline.stop();
  return true;
}

void testEncoders(gpu::Device& device)
{
  const char* ids[] = {"obs_x264",          "obs_x265",        "obs_nvenc_h264_tex", "obs_nvenc_hevc_tex",
                       "obs_nvenc_av1_tex", "h264_texture_amf", "h265_texture_amf",   "av1_texture_amf",
                       "obs_qsv11_v2",      "obs_qsv11_hevc",   "obs_qsv11_av1"};
  for (const char* id : ids) {
    const EncoderCatalogEntry* entry = findEncoder(id);
    assert(entry);
    std::string reason;
    const int64_t start = mediaNowUs();
    const bool available = VideoEncoder::probe(&device, *entry, reason);
    std::printf("%-20s %s%s%s (%lld ms)\n", id, available ? "available" : "unavailable", reason.empty() ? "" : ": ",
                reason.c_str(), (long long)((mediaNowUs() - start) / 1000));
    if (!available) {
      CHECK(entry->hardware);
      continue;
    }
    Recording r;
    std::string error;
    if (!record(device, *entry, r, 1280, 720, 1200, 300, error)) {
      std::printf("  open failed: %s\n", error.c_str());
      CHECK(false);
      continue;
    }
    double luma = 0;
    const int decoded = decodedFrames(r, &luma);
    const auto& c = r.counters;
    std::printf("  zero_copy=%d packets=%zu decoded=%d ticks=%llu composed=%llu stalled=%llu lagged=%llu gpu=%llu ms=%.2f\n",
                r.zeroCopy, r.packets.size(), decoded, (unsigned long long)c.ticks, (unsigned long long)c.composed,
                (unsigned long long)c.stalled, (unsigned long long)c.lagged, (unsigned long long)c.gpuBlocked, c.frameTimeMs);
    CHECK(r.failure.empty());
    CHECK(r.packets.size() > 40 && r.packets.front().keyframe);
    CHECK(!r.stream.extradata.empty());
    CHECK(timestampsValid(r));
    CHECK(decoded == int(r.packets.size()));
    CHECK(std::fabs(luma - limited709(kRed).y) < 3);
    CHECK(r.zeroCopy == entry->hardware);
    // Every tick has exactly one outcome.
    CHECK(c.composed + c.stalled + c.lagged + c.gpuBlocked == c.ticks);
    // The stall is a gap in time and was counted, never a repeat; the frame
    // after it is the requested keyframe.
    int64_t gap = 0;
    bool keyAfterGap = false;
    std::vector<int64_t> pts;
    for (const auto& p : r.packets)
      pts.push_back(p.pts);
    std::sort(pts.begin(), pts.end());
    for (size_t i = 1; i < pts.size(); ++i)
      gap = std::max(gap, pts[i] - pts[i - 1]);
    for (size_t i = 1; i < r.packets.size(); ++i)
      keyAfterGap = keyAfterGap || r.packets[i].keyframe;
    CHECK(gap >= 15 && gap <= 40);
    CHECK(c.stalled >= 15);
    CHECK(keyAfterGap);
  }
}

// The pacer holds the grid: over two seconds at 60 and 144 fps nearly every
// tick is drawn, and timestamps are on the media clock.
void testPacing(gpu::Device& device)
{
  const EncoderCatalogEntry* entry = findEncoder("obs_nvenc_h264_tex");
  std::string reason;
  if (!VideoEncoder::probe(&device, *entry, reason))
    entry = findEncoder("obs_x264");
  Recording r;
  std::string error;
  const int64_t start = mediaNowUs();
  CHECK(record(device, *entry, r, 1920, 1080, 2000, 0, error));
  const int64_t end = mediaNowUs();
  const auto& c = r.counters;
  std::printf("pacing 1080p60 %s: ticks=%llu composed=%llu lagged=%llu gpu=%llu stalled=%llu cpu_ms=%.3f\n", entry->id,
              (unsigned long long)c.ticks, (unsigned long long)c.composed, (unsigned long long)c.lagged,
              (unsigned long long)c.gpuBlocked, (unsigned long long)c.stalled, c.frameTimeMs);
  CHECK(c.ticks >= 115 && c.ticks <= 126);
  // A PC without a GPU draws with its processor and may be too slow for this.
  // Then every tick left out has to be one that waited for the drawing.
  constexpr uint32_t kMicrosoft = 0x1414;
  const uint64_t waited = device.adapter().vendorId == kMicrosoft ? c.gpuBlocked : 0;
  CHECK(c.composed + waited >= c.ticks * 9 / 10);
  if (!r.packets.empty()) {
    const int64_t firstUs = r.packets.front().pts * 1000000 / 60, lastUs = r.packets.back().pts * 1000000 / 60;
    CHECK(firstUs >= start - 20000 && lastUs <= end && lastUs - firstUs > 1800000);
  }
}

// Sessions start while the pipeline idles at 10 fps. Whatever the moment, the
// first frame a consumer gets carries a tick of its own 60 fps grid; one from
// the idle grid is hours off and breaks the clip or the whole recording.
void testSessionStart(gpu::Device& device)
{
  const auto tickAt = [](int64_t us, int64_t fps) { return us * fps / 1000000; };
  const auto tickTimeUs = [](int64_t tick, int64_t fps) { return (tick * 1000000 + fps - 1) / fps; };
  class FirstTick final : public FrameConsumer {
  public:
    explicit FirstTick(gpu::Device& device) : grabber(device, 64, 64) {}
    bool acquireSurface(RenderTarget& target) override { return grabber.acquireSurface(target); }
    void submitSurface(int64_t tick) override
    {
      int64_t none = -1;
      first.compare_exchange_strong(none, tick);
    }
    Grabber grabber;
    std::atomic<int64_t> first{-1};
  };
  VideoPipeline pipeline;
  std::string error;
  CHECK(pipeline.start(device, {{64, 64}, {64, 64}, 60}, error));
  // Another thread that takes the frame lock makes the render thread wait for
  // it between choosing a tick and drawing.
  std::atomic<bool> busy{true};
  std::thread contender([&] {
    while (busy.load())
      pipeline.setFormat({{64, 64}, {64, 64}, 60});
  });
  int wrong = 0, started = 0;
  for (int i = 0; i < 60; ++i) {
    FirstTick consumer(device);
    // Aim at the next idle tick, from 400 us before to 200 us after it.
    const int64_t at = tickTimeUs(tickAt(mediaNowUs(), 10) + 1, 10) - 400 + i * 10;
    std::this_thread::sleep_for(std::chrono::microseconds(std::max<int64_t>(0, at - mediaNowUs() - 2000)));
    while (mediaNowUs() < at) {
    }
    pipeline.setConsumer(&consumer);
    const int64_t expected = tickAt(mediaNowUs(), 60);
    for (int wait = 0; wait < 100 && consumer.first.load() < 0; ++wait)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    pipeline.setConsumer(nullptr);
    const int64_t first = consumer.first.load();
    started += first >= 0;
    wrong += first >= 0 && std::abs(first - expected) > 30;
  }
  busy.store(false);
  contender.join();
  pipeline.stop();
  std::printf("session start: %d of 60 started, %d with a wrong first tick\n", started, wrong);
  CHECK(started >= 55 && wrong == 0);
}

} // namespace

// An argument runs only the session start case, which needs no encoder.
int main(int argc, char**)
{
  logStart();
  platform::initCoreProcess();
  const GraphicsAdapterInfo adapter = platform::selectGraphicsAdapter();
  if (adapter.name.empty()) {
    std::puts("no hardware GPU; skipped");
    logStop();
    return 77;
  }
  {
    std::string error;
    const auto device = gpu::Device::create(adapter, error);
    if (!device) {
      std::printf("device: %s\n", error.c_str());
      logStop();
      return 1;
    }
    testSessionStart(*device);
    if (argc < 2) {
      testColorsAndGeometry(*device);
      testProbes(*device);
      testEncoders(*device);
      testPacing(*device);
    }
    CHECK(!device->lost());
  }
  logStop();
  std::printf(failures ? "%d video pipeline checks FAILED\n" : "video pipeline tests passed\n", failures);
  return failures ? 1 : 0;
}
