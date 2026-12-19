#include "gpu/linux/egl_device.h"

#include "log.h"
#include "platform/linux/render_nodes.h"

#include <algorithm>
#include <cstdio>
#include <string_view>

namespace shard::gpu {

namespace {

// EGL_EXT_device_drm_render_node, missing from older headers.
constexpr EGLint kDrmRenderNodeFile = 0x3377;
// GL_EXT_memory_object
constexpr GLenum kDeviceUuid = 0x9597;

constexpr uint32_t kVendorNvidia = 0x10de;

bool hasExtension(std::string_view list, std::string_view name)
{
  for (size_t at = list.find(name); at != std::string_view::npos; at = list.find(name, at + 1)) {
    const size_t end = at + name.size();
    if ((at == 0 || list[at - 1] == ' ') && (end == list.size() || list[end] == ' '))
      return true;
  }
  return false;
}

std::string queryString(EGLDisplay display, EGLint name)
{
  const char* text = eglQueryString(display, name);
  return text ? text : "";
}

std::string eglErrorText(const char* what)
{
  char text[96];
  std::snprintf(text, sizeof(text), "%s failed (EGL 0x%04x)", what, static_cast<unsigned>(eglGetError()));
  return text;
}

struct DeviceCandidate {
  EGLDeviceEXT device = nullptr;
  std::string renderNode; // "" for the software renderer
};

// The adapter's own EGL device first. The others, software last, keep Shard
// recording where the first one has no usable OpenGL.
std::vector<DeviceCandidate> deviceCandidates(std::string& error)
{
  const auto queryDevices = reinterpret_cast<PFNEGLQUERYDEVICESEXTPROC>(eglGetProcAddress("eglQueryDevicesEXT"));
  const auto queryDeviceString =
      reinterpret_cast<PFNEGLQUERYDEVICESTRINGEXTPROC>(eglGetProcAddress("eglQueryDeviceStringEXT"));
  EGLint count = 0;
  if (!hasExtension(queryString(EGL_NO_DISPLAY, EGL_EXTENSIONS), "EGL_EXT_platform_device") || !queryDevices ||
      !queryDeviceString || !queryDevices(0, nullptr, &count) || count <= 0) {
    error = "the graphics driver has no EGL device support (EGL_EXT_platform_device)";
    return {};
  }
  std::vector<EGLDeviceEXT> devices(static_cast<size_t>(count));
  if (!queryDevices(count, devices.data(), &count))
    count = 0;
  devices.resize(static_cast<size_t>(std::max(count, 0)));

  const auto nodes = platform::renderNodes();
  const platform::RenderNode* preferred = platform::preferredRenderNode(nodes);
  const std::string wanted = preferred ? "/dev/dri/renderD" + std::to_string(preferred->minor) : std::string();

  std::vector<DeviceCandidate> candidates;
  for (EGLDeviceEXT device : devices) {
    const char* extensions = queryDeviceString(device, EGL_EXTENSIONS);
    DeviceCandidate candidate{device, {}};
    if (extensions && hasExtension(extensions, "EGL_EXT_device_drm_render_node"))
      if (const char* node = queryDeviceString(device, kDrmRenderNodeFile))
        candidate.renderNode = node;
    candidates.push_back(std::move(candidate));
  }
  std::stable_sort(candidates.begin(), candidates.end(), [&](const DeviceCandidate& a, const DeviceCandidate& b) {
    const auto rank = [&](const DeviceCandidate& c) {
      return c.renderNode.empty() ? 2 : c.renderNode == wanted ? 0 : 1;
    };
    return rank(a) < rank(b);
  });
  return candidates;
}

} // namespace

// What one attached thread has. Ends with the thread, and the framebuffer and
// vertex array objects, which contexts do not share, with it.
struct EglDevice::ThreadContext {
  EglDevice* device = nullptr;
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  GLuint framebuffer = 0;

  void release()
  {
    if (context != EGL_NO_CONTEXT) {
      eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      eglDestroyContext(display, context);
      eglReleaseThread();
    }
    *this = {};
  }
  ~ThreadContext() { release(); }
  ThreadContext() = default;
  ThreadContext(const ThreadContext&) = delete;
  ThreadContext& operator=(const ThreadContext&) = delete;
  ThreadContext& operator=(ThreadContext&& other) noexcept
  {
    device = other.device;
    display = other.display;
    context = other.context;
    framebuffer = other.framebuffer;
    other.context = EGL_NO_CONTEXT;
    return *this;
  }
};

thread_local EglDevice::ThreadContext EglDevice::thread_;

EglDevice::~EglDevice()
{
  if (thread_.device == this)
    thread_.release();
  if (display_ == EGL_NO_DISPLAY)
    return;
  if (loader_ != EGL_NO_CONTEXT)
    eglDestroyContext(display_, loader_);
  // The display stays initialized: EGL hands out the same one for the same GPU,
  // so a replacement device already uses it.
}

EGLContext EglDevice::createContext(EGLContext shared) const
{
  // The client API is chosen per thread.
  if (!eglBindAPI(EGL_OPENGL_API))
    return EGL_NO_CONTEXT;
  return eglCreateContext(display_, EGL_NO_CONFIG_KHR, shared, contextAttributes_.data());
}

bool EglDevice::openDisplay(EGLDeviceEXT device, std::string& error)
{
  display_ = eglGetPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, device, nullptr);
  EGLint major = 0, minor = 0;
  if (display_ == EGL_NO_DISPLAY || !eglInitialize(display_, &major, &minor)) {
    error = eglErrorText("eglInitialize");
    return false;
  }
  extensions_ = queryString(display_, EGL_EXTENSIONS);
  if (major < 1 || (major == 1 && minor < 5) || !hasExtension(extensions_, "EGL_KHR_no_config_context")) {
    error = "EGL 1.5 with EGL_KHR_no_config_context is needed, the driver has " + std::to_string(major) + "." +
            std::to_string(minor);
    return false;
  }

  const std::vector<EGLint> version{EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 4,
                                    EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT};
  const std::vector<EGLint> resets{EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY, EGL_LOSE_CONTEXT_ON_RESET};
  const bool priorities = hasExtension(extensions_, "EGL_IMG_context_priority");
  const std::vector<EGLint> high{EGL_CONTEXT_PRIORITY_LEVEL_IMG, EGL_CONTEXT_PRIORITY_HIGH_IMG};
  // Both extras are refused by some drivers, or without privileges.
  for (const auto& [withPriority, withResets] : {std::pair{true, true}, {false, true}, {true, false}, {false, false}}) {
    if (withPriority && !priorities)
      continue;
    contextAttributes_ = version;
    if (withPriority)
      contextAttributes_.insert(contextAttributes_.end(), high.begin(), high.end());
    if (withResets)
      contextAttributes_.insert(contextAttributes_.end(), resets.begin(), resets.end());
    contextAttributes_.push_back(EGL_NONE);
    loader_ = createContext(EGL_NO_CONTEXT);
    if (loader_ != EGL_NO_CONTEXT)
      break;
  }
  if (loader_ == EGL_NO_CONTEXT) {
    error = eglErrorText("creating an OpenGL 4.4 context");
    return false;
  }
  if (priorities) {
    // A request above the process' rights is lowered without an error.
    EGLint level = 0;
    eglQueryContext(display_, loader_, EGL_CONTEXT_PRIORITY_LEVEL_IMG, &level);
    priority_ = level == EGL_CONTEXT_PRIORITY_HIGH_IMG ? PriorityResult::Success : PriorityResult::Failed;
  }
  return true;
}

void EglDevice::readImportFormats()
{
  importFormats_.clear();
  const auto queryFormats =
      reinterpret_cast<PFNEGLQUERYDMABUFFORMATSEXTPROC>(eglGetProcAddress("eglQueryDmaBufFormatsEXT"));
  const auto queryModifiers =
      reinterpret_cast<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>(eglGetProcAddress("eglQueryDmaBufModifiersEXT"));
  if (!gl_.EGLImageTargetTexture2D || !hasExtension(extensions_, "EGL_EXT_image_dma_buf_import"))
    return;
  // NVIDIA's driver does not know a picture's layout unless it is told.
  const bool implicitLayout = adapter_.vendorId != kVendorNvidia;
  std::vector<EGLint> formats;
  if (hasExtension(extensions_, "EGL_EXT_image_dma_buf_import_modifiers") && queryFormats && queryModifiers) {
    EGLint count = 0;
    if (queryFormats(display_, 0, nullptr, &count) && count > 0) {
      formats.resize(static_cast<size_t>(count));
      if (!queryFormats(display_, count, formats.data(), &count))
        count = 0;
      formats.resize(static_cast<size_t>(count));
    }
  }
  for (const EGLint drm : formats) {
    ImportFormat format{static_cast<uint32_t>(drm), {}};
    EGLint count = 0;
    if (queryModifiers(display_, drm, 0, nullptr, nullptr, &count) && count > 0) {
      std::vector<EGLuint64KHR> modifiers(static_cast<size_t>(count));
      std::vector<EGLBoolean> externalOnly(static_cast<size_t>(count));
      if (queryModifiers(display_, drm, count, modifiers.data(), externalOnly.data(), &count))
        for (size_t i = 0; i < static_cast<size_t>(count); i++)
          if (!externalOnly[i]) // usable as an ordinary 2D texture
            format.modifiers.push_back(modifiers[i]);
    }
    if (implicitLayout)
      format.modifiers.push_back(kModifierInvalid);
    if (!format.modifiers.empty())
      importFormats_.push_back(std::move(format));
  }
}

bool EglDevice::open(std::string& error)
{
  for (const auto& candidate : deviceCandidates(error)) {
    std::string reason;
    bool ready = openDisplay(candidate.device, reason);
    if (ready) {
      Use use(*this);
      ready = static_cast<bool>(use);
      std::string missing;
      if (!ready)
        reason = eglErrorText("eglMakeCurrent");
      else if (!gl_.load(missing)) {
        reason = "the OpenGL driver lacks " + missing;
        ready = false;
      } else {
        renderNode_ = candidate.renderNode;
        if (gl_.GetUnsignedBytei_v)
          gl_.GetUnsignedBytei_v(kDeviceUuid, 0, uuid_.data());
        gl_.GetError();
        readImportFormats();
        const auto text = [&](GLenum name) {
          const GLubyte* value = gl_.GetString(name);
          return value ? reinterpret_cast<const char*>(value) : "?";
        };
        logFormat("[gpu] OpenGL %s on %s (%s), dma-buf formats: %zu, priority: %s", text(GL_VERSION), text(GL_RENDERER),
                  renderNode_.empty() ? "software" : renderNode_.c_str(), importFormats_.size(),
                  priority_ == PriorityResult::Success ? "high" : "normal");
      }
    }
    if (ready) {
      if (renderNode_.empty())
        logLine("[gpu][warn] no GPU with OpenGL 4.4 was found; frames are drawn by the CPU, which costs performance");
      return true;
    }
    logFormat("[gpu][warn] %s: %s", candidate.renderNode.empty() ? "software renderer" : candidate.renderNode.c_str(),
              reason.c_str());
    error = reason;
    if (display_ != EGL_NO_DISPLAY && loader_ != EGL_NO_CONTEXT)
      eglDestroyContext(display_, loader_);
    loader_ = EGL_NO_CONTEXT;
    priority_ = PriorityResult::Unknown;
  }
  return false;
}

bool EglDevice::attachThread()
{
  if (thread_.device == this)
    return true;
  thread_.release();
  ThreadContext fresh;
  fresh.context = createContext(loader_);
  if (fresh.context == EGL_NO_CONTEXT) {
    if (!lost_.exchange(true))
      logFormat("[gpu][error] no OpenGL context for the render thread (EGL 0x%04x)",
                static_cast<unsigned>(eglGetError()));
    return false;
  }
  fresh.display = display_;
  if (!eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, fresh.context))
    return false; // `fresh` destroys the context
  fresh.device = this;
  GLuint vertexArray = 0; // the core profile draws nothing without one
  gl_.GenVertexArrays(1, &vertexArray);
  gl_.BindVertexArray(vertexArray);
  gl_.GenFramebuffers(1, &fresh.framebuffer);
  gl_.PixelStorei(GL_PACK_ALIGNMENT, 4);
  thread_ = std::move(fresh);
  return true;
}

EglDevice::Use::Use(EglDevice& device) : device_(device)
{
  if (thread_.device == &device) {
    current_ = true;
    return;
  }
  lock_ = std::unique_lock(device.loaderMutex_);
  current_ = eglBindAPI(EGL_OPENGL_API) &&
             eglMakeCurrent(device.display_, EGL_NO_SURFACE, EGL_NO_SURFACE, device.loader_);
}

EglDevice::Use::~Use()
{
  if (!lock_.owns_lock())
    return;
  if (current_ && device_.gl_.Flush)
    device_.gl_.Flush();
  eglMakeCurrent(device_.display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

GLuint EglDevice::importTexture(const DmaBufImage& image, std::string& error) const
{
  static constexpr EGLint kPlane[kMaxDmaBufPlanes][5] = {
      {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE0_PITCH_EXT,
       EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT},
      {EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
       EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT},
      {EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT,
       EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT},
      {EGL_DMA_BUF_PLANE3_FD_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT,
       EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT},
  };
  if (!gl_.EGLImageTargetTexture2D || image.planeCount < 1 || image.planeCount > kMaxDmaBufPlanes) {
    error = "dma-buf import is not supported";
    return 0;
  }
  std::vector<EGLAttrib> attributes{EGL_WIDTH,
                                    static_cast<EGLAttrib>(image.width),
                                    EGL_HEIGHT,
                                    static_cast<EGLAttrib>(image.height),
                                    EGL_LINUX_DRM_FOURCC_EXT,
                                    static_cast<EGLAttrib>(image.format)};
  const auto add = [&](EGLint name, uint32_t value) {
    attributes.push_back(name);
    attributes.push_back(static_cast<EGLAttrib>(value));
  };
  for (int i = 0; i < image.planeCount; i++) {
    const auto& plane = image.planes[i];
    attributes.push_back(kPlane[i][0]);
    attributes.push_back(plane.fd);
    add(kPlane[i][1], plane.offset);
    add(kPlane[i][2], plane.stride);
    if (image.modifier != kModifierInvalid) {
      add(kPlane[i][3], static_cast<uint32_t>(image.modifier));
      add(kPlane[i][4], static_cast<uint32_t>(image.modifier >> 32));
    }
  }
  attributes.push_back(EGL_NONE);
  const EGLImage picture =
      eglCreateImage(display_, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes.data());
  if (picture == EGL_NO_IMAGE) {
    char text[128];
    std::snprintf(text, sizeof(text), "%s %ux%u with layout 0x%016llx cannot be imported (EGL 0x%04x)",
                  fourccName(image.format).c_str(), image.width, image.height,
                  static_cast<unsigned long long>(image.modifier), static_cast<unsigned>(eglGetError()));
    error = text;
    return 0;
  }
  while (gl_.GetError() != GL_NO_ERROR) {
  }
  GLuint name = 0;
  gl_.GenTextures(1, &name);
  gl_.BindTexture(GL_TEXTURE_2D, name);
  gl_.EGLImageTargetTexture2D(GL_TEXTURE_2D, picture);
  const GLenum status = gl_.GetError();
  // Without this a texture of one level counts as incomplete.
  gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
  gl_.BindTexture(GL_TEXTURE_2D, 0);
  eglDestroyImage(display_, picture); // the texture holds on to the memory
  if (status != GL_NO_ERROR) {
    gl_.DeleteTextures(1, &name);
    char text[96];
    std::snprintf(text, sizeof(text), "%s picture cannot be used as a texture (GL 0x%04x)",
                  fourccName(image.format).c_str(), static_cast<unsigned>(status));
    error = text;
    return 0;
  }
  return name;
}

bool EglDevice::drawInto(GLuint texture, uint32_t width, uint32_t height)
{
  gl_.BindFramebuffer(GL_FRAMEBUFFER, thread_.framebuffer);
  gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  gl_.Viewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
  return gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

bool EglDevice::canDrawInto(GLuint texture) const
{
  GLuint framebuffer = 0;
  gl_.GenFramebuffers(1, &framebuffer);
  gl_.BindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  const bool complete = gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
  gl_.DeleteFramebuffers(1, &framebuffer);
  return complete;
}

void EglDevice::checkReset()
{
  if (!gl_.GetGraphicsResetStatus || lost_.load(std::memory_order_relaxed))
    return;
  const GLenum status = gl_.GetGraphicsResetStatus();
  if (status != GL_NO_ERROR && !lost_.exchange(true))
    logFormat("[gpu][error] the GPU was reset (0x%04x)", static_cast<unsigned>(status));
}

EglDevice& egl(Device& device) { return static_cast<EglDevice&>(device); }

std::unique_ptr<Device> Device::create(const GraphicsAdapterInfo& adapter, std::string& error)
{
  auto device = std::make_unique<EglDevice>(adapter);
  if (!device->open(error))
    return nullptr;
  return device;
}

} // namespace shard::gpu
