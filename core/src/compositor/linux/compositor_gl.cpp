#include "compositor/compositor.h"

#include "compositor/draw_constants.h"
#include "compositor/linux/compose_glsl.h"
#include "gpu/linux/egl_device.h"
#include "log.h"

#include <deque>
#include <utility>

namespace shard {

namespace {

struct Probe {
  GLuint buffer = 0;
  const uint8_t* pixels = nullptr; // mapped for the buffer's whole life
  GLsync done = nullptr;           // null: nothing queued
};

class CompositorGl final : public Compositor {
public:
  explicit CompositorGl(gpu::EglDevice& device) : device_(device), gl_(device.gl()) {}

  ~CompositorGl() override
  {
    gpu::EglDevice::Use use(device_);
    if (!use)
      return;
    for (GLsync sync : frames_)
      gl_.DeleteSync(sync);
    for (auto& probe : probes_) {
      if (probe.done)
        gl_.DeleteSync(probe.done);
      if (probe.buffer)
        gl_.DeleteBuffers(1, &probe.buffer);
    }
    for (GLuint texture : {canvas_, probeTarget_})
      if (texture)
        gl_.DeleteTextures(1, &texture);
    for (GLuint program : {color_, cursor_, luma_, chroma_})
      if (program)
        gl_.DeleteProgram(program);
    if (sampler_)
      gl_.DeleteSamplers(1, &sampler_);
  }

  bool init(std::string& error)
  {
    gpu::EglDevice::Use use(device_);
    if (!use) {
      error = "no OpenGL context";
      return false;
    }
    if (!(color_ = gl_.program(glsl::kVertex, glsl::kColor, error)) ||
        !(cursor_ = gl_.program(glsl::kVertex, glsl::kCursor, error)) ||
        !(luma_ = gl_.program(glsl::kVertex, glsl::kLuma, error)) ||
        !(chroma_ = gl_.program(glsl::kVertex, glsl::kChroma, error)))
      return false;
    gl_.GenSamplers(1, &sampler_);
    gl_.SamplerParameteri(sampler_, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl_.SamplerParameteri(sampler_, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl_.SamplerParameteri(sampler_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl_.SamplerParameteri(sampler_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    probeTarget_ = gl_.texture(GL_RGBA8, kProbeWidth, kProbeHeight);
    if (!probeTarget_) {
      error = "probe texture could not be created";
      return false;
    }
    constexpr GLsizeiptr kBytes = kProbeWidth * kProbeHeight * 4;
    constexpr GLbitfield kMapping = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    for (auto& probe : probes_) {
      gl_.GenBuffers(1, &probe.buffer);
      gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, probe.buffer);
      gl_.BufferStorage(GL_PIXEL_PACK_BUFFER, kBytes, nullptr, kMapping | GL_CLIENT_STORAGE_BIT);
      probe.pixels = static_cast<const uint8_t*>(gl_.MapBufferRange(GL_PIXEL_PACK_BUFFER, 0, kBytes, kMapping));
      gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      if (!probe.pixels) {
        error = "probe buffer could not be mapped";
        return false;
      }
    }
    return true;
  }

  bool compose(const DrawLayer* layers, size_t count, CaptureSize canvas, CaptureSize output,
               const RenderTarget* target, bool keepCanvas) override
  {
    if (!canvas.valid() || !output.valid() || !device_.attachThread())
      return false;
    // Layers are opaque, so everything under the topmost full-canvas one is
    // invisible.
    size_t first = 0;
    for (size_t i = count; i-- > 0;) {
      if (coversCanvas(layers[i].rect, canvas)) {
        first = i;
        break;
      }
    }
    if (target && !keepCanvas && count && first == count - 1 && coversCanvas(layers[first].rect, canvas) &&
        !layers[first].frame.cursor.texture)
      return convert(*target, constantsFor(layers[first], canvas, output, true), layers[first].frame.texture);

    if (!ensureCanvas(output) || !device_.drawInto(canvas_, output.width, output.height))
      return false;
    gl_.ClearColor(0, 0, 0, 1);
    gl_.Clear(GL_COLOR_BUFFER_BIT);
    for (size_t i = first; i < count; ++i) {
      const DrawLayer& layer = layers[i];
      draw(color_, constantsFor(layer, canvas, output, false), layer.frame.texture);
      if (layer.frame.cursor.texture)
        drawCursor(layer, canvas);
    }
    return !target || convert(*target, fullCopy(output), gpu::textureView(canvas_));
  }

  // Encoder surfaces are attached for one drawing only; nothing is kept.
  void forgetTargets() override {}

  void submit() override
  {
    if (!device_.attachThread())
      return;
    if (GLsync sync = gl_.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0))
      frames_.push_back(sync);
    gl_.Flush();
    device_.checkReset();
  }

  unsigned framesInFlight() override
  {
    if (!device_.attachThread())
      return 0;
    while (!frames_.empty() && finished(frames_.front())) {
      gl_.DeleteSync(frames_.front());
      frames_.pop_front();
    }
    return static_cast<unsigned>(frames_.size());
  }

  bool probeSource(int slot, const SourceFrame& frame) override
  {
    if (!frame.texture || !frame.width || !frame.height)
      return false;
    const DrawLayer layer{frame, {}, {0, 0, static_cast<float>(frame.width), static_cast<float>(frame.height)}};
    DrawConstants constants =
        constantsFor(layer, {frame.width, frame.height}, {kProbeWidth, kProbeHeight}, true);
    constants.taps = 1; // sparse sampling is enough for black/frozen detection
    return probe(slot, constants, frame.texture);
  }

  bool probeCanvas(int slot) override
  {
    return canvas_ && probe(slot, fullCopy({kProbeWidth, kProbeHeight}), gpu::textureView(canvas_));
  }

  bool readProbe(int slot, const ProbeReader& read) override
  {
    Probe& entry = probes_[slot];
    if (!entry.done || !device_.attachThread() || !finished(entry.done))
      return false;
    gl_.DeleteSync(entry.done);
    entry.done = nullptr;
    read(entry.pixels, kProbeWidth * 4);
    return true;
  }

private:
  bool finished(GLsync sync) const
  {
    // A lost context answers GL_WAIT_FAILED: nothing is pending any more.
    return gl_.ClientWaitSync(sync, 0, 0) != GL_TIMEOUT_EXPIRED;
  }

  void draw(GLuint program, const DrawConstants& c, gpu::TextureView texture) const
  {
    gl_.UseProgram(program);
    gl_.Uniform4fv(glsl::kDst, 1, c.dst);
    gl_.Uniform4fv(glsl::kUv, 1, c.uv);
    gl_.Uniform4fv(glsl::kUvBounds, 1, c.uvBounds);
    gl_.Uniform2fv(glsl::kOutTexel, 1, c.outTexel);
    gl_.Uniform1ui(glsl::kMode, c.mode);
    gl_.Uniform1ui(glsl::kTaps, c.taps);
    gl_.Uniform1f(glsl::kLevels, c.levels);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, gpu::textureName(texture));
    gl_.BindSampler(0, sampler_);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gl_.BindSampler(0, 0);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
  }

  void drawCursor(const DrawLayer& layer, CaptureSize canvas) const
  {
    const auto constants = cursorConstants(layer, canvas);
    if (!constants)
      return;
    gl_.Enable(GL_BLEND);
    // Inverting cursors: see CursorOverlay::invert. The canvas stays opaque.
    gl_.BlendFuncSeparate(layer.frame.cursor.invert ? GL_ONE_MINUS_DST_COLOR : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                          GL_ZERO, GL_ONE);
    draw(cursor_, *constants, layer.frame.cursor.texture);
    gl_.Disable(GL_BLEND);
  }

  bool convert(const RenderTarget& target, const DrawConstants& constants, gpu::TextureView texture)
  {
    const auto* surface = static_cast<const gpu::Nv12Target*>(target.texture);
    if (!surface || !device_.drawInto(surface->luma, target.width, target.height))
      return reportTarget();
    draw(luma_, constants, texture);
    if (!device_.drawInto(surface->chroma, target.width / 2, target.height / 2))
      return reportTarget();
    draw(chroma_, constants, texture);
    return true;
  }

  bool reportTarget()
  {
    if (!std::exchange(targetReported_, true))
      logFormat("[compositor][error] the encoder's surface cannot be drawn into");
    return false;
  }

  bool probe(int slot, const DrawConstants& constants, gpu::TextureView texture)
  {
    Probe& entry = probes_[slot];
    if (!device_.attachThread() || !device_.drawInto(probeTarget_, kProbeWidth, kProbeHeight))
      return false;
    draw(color_, constants, texture);
    gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, entry.buffer);
    gl_.ReadPixels(0, 0, kProbeWidth, kProbeHeight, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    if (entry.done)
      gl_.DeleteSync(entry.done);
    entry.done = gl_.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    return entry.done != nullptr;
  }

  bool ensureCanvas(CaptureSize size)
  {
    if (canvas_ && canvasSize_ == size)
      return true;
    if (canvas_)
      gl_.DeleteTextures(1, &canvas_);
    canvas_ = gl_.texture(GL_RGBA8, size.width, size.height);
    if (!canvas_) {
      logFormat("[compositor][error] canvas %ux%u could not be created", size.width, size.height);
      return false;
    }
    canvasSize_ = size;
    return true;
  }

  gpu::EglDevice& device_;
  const gpu::GlFunctions& gl_;
  GLuint color_ = 0, cursor_ = 0, luma_ = 0, chroma_ = 0;
  GLuint sampler_ = 0;
  std::deque<GLsync> frames_;
  CaptureSize canvasSize_;
  GLuint canvas_ = 0;
  GLuint probeTarget_ = 0;
  Probe probes_[kProbeSlots];
  bool targetReported_ = false;
};

} // namespace

std::unique_ptr<Compositor> Compositor::create(gpu::Device& device, std::string& error)
{
  auto compositor = std::make_unique<CompositorGl>(gpu::egl(device));
  if (!compositor->init(error))
    return nullptr;
  return compositor;
}

} // namespace shard
