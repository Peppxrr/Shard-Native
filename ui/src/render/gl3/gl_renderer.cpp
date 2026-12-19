// Context, frames and pacing for the OpenGL backend.
#include "render/gl3/gl_renderer.h"

#include "render/gl3/gl_backend.h"
#include "render/recorder.h"

#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_video.h>

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Log.h>

#include <algorithm>
#include <chrono>

namespace shard::ui {

namespace {

class GlRenderer;

// The context and everything uploaded to it, for all windows. It is always
// current, in the window that was drawn last or in the first one.
class Device {
public:
  explicit Device(SDL_Window* home) : recorder(backend), home_(home)
  {
    backend.needDevice = [this] { return ensure(); };
  }

  ~Device()
  {
    if (video_)
      SDL_QuitSubSystem(SDL_INIT_VIDEO);
  }

  bool ready() const { return context_ != nullptr; }

  bool ensure()
  {
    if (ready())
      return true;
    std::string error;
    if (create(error))
      return true;
    complain(error);
    return false;
  }

  bool create(std::string& error)
  {
    if (createContext(error) && backend.attach(error)) {
      const auto text = [this](GLenum name) { return std::string(reinterpret_cast<const char*>(backend.gl().GetString(name))); };
      adapter = text(GL_RENDERER);
      api = text(GL_VERSION);
      api = "OpenGL " + api.substr(0, api.find(' '));
      return true;
    }
    destroy();
    return false;
  }

  void complain(const std::string& error)
  {
    if (error != lastError_)
      Rml::Log::Message(Rml::Log::LT_ERROR, "OpenGL: %s", error.c_str());
    lastError_ = error;
  }

  // Null: the first window.
  bool enter(SDL_Window* window) { return SDL_GL_MakeCurrent(window ? window : home_ ? home_ : helper_, context_); }

  bool wasReset() const { return backend.gl().GetGraphicsResetStatus && backend.gl().GetGraphicsResetStatus() != GL_NO_ERROR; }

  void lost(const char* what)
  {
    Rml::Log::Message(Rml::Log::LT_WARNING, "%s, starting over.", what);
    release();
  }

  // Everybody lets go of it, whether it still works or not.
  void release();
  void destroy();
  // Once no window has anything on it.
  void releaseUnused();
  // Whoever plays videos starts again, with pictures in system memory.
  void refuseDecoderPictures();

  bool takesDecoderPictures() const { return !copyVideo_ && backend.importsDmaBufs(); }

  GlBackend backend;
  FrameRecorder recorder;
  std::vector<GlRenderer*> windows;
  std::string adapter, api;

private:
  bool createContext(std::string& error)
  {
    if (!home_ && !createHelper()) {
      error = SDL_GetError();
      return false;
    }
    // One that tells about a reset of the graphics card, if the driver has it.
    for (const bool robust : {true, false}) {
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, robust ? SDL_GL_CONTEXT_ROBUST_ACCESS_FLAG : 0);
      SDL_GL_SetAttribute(SDL_GL_CONTEXT_RESET_NOTIFICATION, robust ? SDL_GL_CONTEXT_RESET_LOSE_CONTEXT : SDL_GL_CONTEXT_RESET_NO_NOTIFICATION);
      askForResetNotices(robust);
      context_ = SDL_GL_CreateContext(home_ ? home_ : helper_);
      if (context_)
        break;
    }
    askForResetNotices(false);
    if (!context_)
      error = SDL_GetError();
    return context_ != nullptr;
  }

  // Contexts need a window, pictures without one are drawn all the same.
  bool createHelper()
  {
    if (!video_ && !SDL_InitSubSystem(SDL_INIT_VIDEO)) {
      SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen"); // no desktop, as in a build service
      if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
        return false;
    }
    video_ = true;
    prepareOpenGl();
    helper_ = SDL_CreateWindow("", 1, 1, SDL_WINDOW_HIDDEN | SDL_WINDOW_OPENGL);
    return helper_ != nullptr;
  }

  SDL_Window* home_;
  SDL_Window* helper_ = nullptr;
  SDL_GLContext context_ = nullptr;
  bool video_ = false, copyVideo_ = false;
  std::string lastError_;
};

class GlRenderer final : public Renderer {
public:
  GlRenderer(std::shared_ptr<Device> device, const RendererOptions& options)
      : gpu_(std::move(device)), window_(options.window), width_(std::max(1, options.width)), height_(std::max(1, options.height)),
        background_(options.background)
  {
    gpu_->windows.push_back(this);
  }

  ~GlRenderer() override
  {
    destroySurface();
    std::erase(gpu_->windows, this);
    if (gpu_->windows.empty()) {
      gpu_->destroy(); // RmlUi has shut down
      return;
    }
    if (gpu_->ready())
      gpu_->enter(nullptr); // this window is about to go
    gpu_->releaseUnused();
  }

  std::unique_ptr<Renderer> createSibling(const RendererOptions& options, std::string& error) override
  {
    auto sibling = std::make_unique<GlRenderer>(gpu_, options);
    return sibling->create(error) ? std::move(sibling) : nullptr;
  }

  bool create(std::string& error)
  {
    ready_ = gpu_->ready() || gpu_->create(error);
    return ready_;
  }

  Rml::RenderInterface& rml() override { return gpu_->recorder; }

  void resize(int width, int height) override
  {
    width = std::max(1, width);
    height = std::max(1, height);
    if (width == width_ && height == height_)
      return;
    width_ = width;
    height_ = height;
    frame_.reset();
    resized_ = true;
    history_.valid = false;
  }

  void setBackground(Rml::Colourb color) override
  {
    background_ = color;
    history_.valid = false;
  }

  bool waitForFrame() override
  {
    // Drivers let several frames queue up, each as late as a whole refresh.
    if (fence_) {
      constexpr GLuint64 kTenthOfASecond = 100'000'000;
      const Gl& gl = gpu_->backend.gl();
      gl.ClientWaitSync(fence_, GL_SYNC_FLUSH_COMMANDS_BIT, kTenthOfASecond);
      gl.DeleteSync(std::exchange(fence_, nullptr));
    }
    return true;
  }

  void beginFrame() override
  {
    if (std::string error; !hasDevice() && !create(error))
      gpu_->complain(error);
    gpu_->recorder.begin(history_);
  }

  FrameResult endFrame(bool force) override
  {
    FrameRecorder& recorder = gpu_->recorder;
    GlBackend& backend = gpu_->backend;
    if (!hasDevice()) {
      recorder.end(false);
      return FrameResult::Skipped;
    }
    if (!force && !recorder.changed()) {
      recorder.end(false);
      ++stats_.framesUnchanged;
      return FrameResult::Unchanged;
    }
    const bool entered = gpu_->enter(window_);
    if (entered && !frame_)
      frame_ = backend.createFrame(width_, height_);
    if (!entered || !frame_) {
      recorder.end(false);
      gpu_->lost(entered ? "The graphics card has no room for a frame" : SDL_GetError());
      return FrameResult::Skipped;
    }

    const auto start = std::chrono::steady_clock::now();
    backend.beginFrame(*frame_, background_);
    recorder.replay();
    recorder.end(true);
    stats_.replayMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

    if (window_) {
      backend.show(*frame_);
      // While an edge is being dragged the new size should be on screen as
      // soon as possible, not at the refresh after the next one.
      SDL_GL_SetSwapInterval(resized_ ? 0 : 1);
      resized_ = false;
      if (!SDL_GL_SwapWindow(window_)) {
        gpu_->lost(SDL_GetError());
        return FrameResult::Skipped;
      }
      const Gl& gl = backend.gl();
      if (fence_)
        gl.DeleteSync(fence_);
      fence_ = gl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
    if (gpu_->wasReset()) {
      gpu_->lost("The graphics card was reset");
      return FrameResult::Skipped;
    }
    if (backend.takeRefusal())
      gpu_->refuseDecoderPictures();
    ++stats_.framesPresented;
    return FrameResult::Presented;
  }

  bool readPixels(PixelImage& out) override
  {
    if (window_ || !frame_)
      return false;
    gpu_->backend.read(*frame_, out);
    return true;
  }

  media::GpuContext gpuContext() override
  {
    media::GpuContext gpu;
    if (gpu_->ensure() && gpu_->takesDecoderPictures())
      gpu.eglDisplay = SDL_EGL_GetCurrentDisplay();
    return gpu;
  }

  void trim() override
  {
    if (!gpu_->ready())
      return;
    gpu_->backend.trimTargets();
    if (window_)
      frame_.reset(); // on the screen it lives on
  }

  void releaseDevice() override
  {
    destroySurface();
    gpu_->releaseUnused();
  }

  bool hasDevice() const override { return ready_ && gpu_->ready(); }
  void onDeviceLost(std::function<void()> callback) override { lostCallbacks_.push_back(std::move(callback)); }

  void displayChanged() override {} // the desktop brings the picture to any monitor

  RenderStats stats() const override
  {
    RenderStats s = stats_;
    s.api = gpu_->api;
    s.adapter = gpu_->adapter;
    s.commands = history_.count;
    s.layerBytes = gpu_->backend.layerBytes();
    if (frame_)
      s.layerBytes += static_cast<uint64_t>(width_) * static_cast<uint64_t>(height_) * 4;
    s.textureBytes = gpu_->backend.textureBytes();
    s.geometryBytes = gpu_->backend.geometryBytes();
    return s;
  }

  // For Device.
  void deviceLost()
  {
    for (const auto& callback : lostCallbacks_)
      callback();
  }
  void destroySurface()
  {
    if (gpu_->ready()) {
      if (fence_)
        gpu_->backend.gl().DeleteSync(fence_);
      frame_.reset();
    }
    fence_ = nullptr;
    ready_ = history_.valid = false;
  }

private:
  std::shared_ptr<Device> gpu_;
  SDL_Window* window_;
  int width_, height_;
  Rml::Colourb background_;

  std::unique_ptr<GlBackend::Surface> frame_;
  GLsync fence_ = nullptr; // behind the last frame
  bool ready_ = false, resized_ = false;
  FrameRecorder::History history_;
  std::vector<std::function<void()>> lostCallbacks_;
  RenderStats stats_;
};

void Device::release()
{
  if (!ready())
    return;
  for (GlRenderer* window : windows)
    window->deviceLost();
  Rml::ReleaseCompiledGeometry(&recorder);
  Rml::ReleaseTextures(&recorder);
  destroy();
}

void Device::releaseUnused()
{
  if (std::none_of(windows.begin(), windows.end(), [](const GlRenderer* w) { return w->hasDevice(); }))
    release();
}

void Device::destroy()
{
  for (GlRenderer* window : windows)
    window->destroySurface();
  backend.detach();
  if (context_)
    SDL_GL_DestroyContext(std::exchange(context_, nullptr));
  if (helper_)
    SDL_DestroyWindow(std::exchange(helper_, nullptr));
}

void Device::refuseDecoderPictures()
{
  copyVideo_ = true;
  for (GlRenderer* window : windows)
    window->deviceLost();
}

} // namespace

bool prepareOpenGl()
{
  const std::pair<SDL_GLAttr, int> attributes[] = {
      {SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE}, {SDL_GL_CONTEXT_MAJOR_VERSION, 3}, {SDL_GL_CONTEXT_MINOR_VERSION, 3},
      {SDL_GL_DOUBLEBUFFER, 1}, {SDL_GL_RED_SIZE, 8}, {SDL_GL_GREEN_SIZE, 8}, {SDL_GL_BLUE_SIZE, 8}, {SDL_GL_ALPHA_SIZE, 0},
      {SDL_GL_DEPTH_SIZE, 0}, {SDL_GL_STENCIL_SIZE, 0},
  };
  bool ok = true;
  for (const auto& [attribute, value] : attributes)
    ok &= SDL_GL_SetAttribute(attribute, value);
  return ok;
}

std::unique_ptr<Renderer> createGlRenderer(const RendererOptions& options, std::string& error)
{
  auto renderer = std::make_unique<GlRenderer>(std::make_shared<Device>(options.window), options);
  return renderer->create(error) ? std::move(renderer) : nullptr;
}

} // namespace shard::ui
