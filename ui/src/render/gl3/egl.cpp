#include "render/gl3/egl.h"

// SDL's copy of the headers, without those of any window system.
#define SDL_USE_BUILTIN_OPENGL_DEFINITIONS
#define EGL_NO_PLATFORM_SPECIFIC_TYPES
#include <SDL3/SDL_egl.h>

#include <SDL3/SDL_opengl.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_video.h>

#include <cstdio>
#include <cstring>
#include <iterator>

namespace shard::ui {

namespace {

constexpr uint32_t fourcc(const char (&name)[5])
{
  return static_cast<uint32_t>(name[0]) | static_cast<uint32_t>(name[1]) << 8 | static_cast<uint32_t>(name[2]) << 16 |
         static_cast<uint32_t>(name[3]) << 24;
}

constexpr uint64_t kImpliedLayout = (1ull << 56) - 1; // DRM_FORMAT_MOD_INVALID

using ImageTargetTexture = void(GLAPIENTRY*)(GLenum target, void* image);
using ImageTargetStorage = void(GLAPIENTRY*)(GLenum target, void* image, const GLint* attributes);

bool hasWord(const char* list, const char* word)
{
  const size_t length = std::strlen(word);
  for (const char* at = list; at && (at = std::strstr(at, word)); at += length)
    if ((at == list || at[-1] == ' ') && (at[length] == ' ' || at[length] == '\0'))
      return true;
  return false;
}

SDL_EGLint* SDLCALL resetAttributes(void*, SDL_EGLDisplay, SDL_EGLConfig)
{
  constexpr SDL_EGLint values[] = {EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY, EGL_LOSE_CONTEXT_ON_RESET, EGL_NONE};
  auto* out = static_cast<SDL_EGLint*>(SDL_malloc(sizeof values));
  if (out)
    std::memcpy(out, values, sizeof values);
  return out;
}

} // namespace

void askForResetNotices(bool on) { SDL_EGL_SetAttributeCallbacks(nullptr, nullptr, on ? resetAttributes : nullptr, nullptr); }

void DmaBufs::load()
{
  *this = {};
  void* display = SDL_EGL_GetCurrentDisplay();
  const auto query = reinterpret_cast<PFNEGLQUERYSTRINGPROC>(SDL_EGL_GetProcAddress("eglQueryString"));
  if (!display || !query)
    return;
  const char* extensions = query(display, EGL_EXTENSIONS);
  if (!hasWord(extensions, "EGL_EXT_image_dma_buf_import"))
    return;
  modifiers_ = hasWord(extensions, "EGL_EXT_image_dma_buf_import_modifiers");
  // Mesa offers the first for desktop OpenGL as well, NVIDIA's driver the second.
  if (SDL_GL_ExtensionSupported("GL_OES_EGL_image"))
    setTexture_ = reinterpret_cast<void*>(SDL_GL_GetProcAddress("glEGLImageTargetTexture2DOES"));
  if (!setTexture_ && SDL_GL_ExtensionSupported("GL_EXT_EGL_image_storage")) {
    setTexture_ = reinterpret_cast<void*>(SDL_GL_GetProcAddress("glEGLImageTargetTexStorageEXT"));
    storage_ = true;
  }
  destroyImage_ = reinterpret_cast<void*>(SDL_EGL_GetProcAddress("eglDestroyImageKHR"));
  if (setTexture_ && destroyImage_)
    createImage_ = reinterpret_cast<void*>(SDL_EGL_GetProcAddress("eglCreateImageKHR"));
  display_ = display;
}

bool DmaBufs::import(const media::VideoFrame& frame, int plane, std::string& error) const
{
  if (!available()) {
    error = "the driver cannot import DMA-BUFs";
    return false;
  }
  const bool deep = frame.format == media::FrameFormat::P010;
  const uint32_t format = plane ? (deep ? fourcc("GR32") : fourcc("GR88")) : (deep ? fourcc("R16 ") : fourcc("R8  "));
  const int width = plane ? (frame.width + 1) / 2 : frame.width, height = plane ? (frame.height + 1) / 2 : frame.height;
  EGLint attributes[] = {EGL_WIDTH, width, EGL_HEIGHT, height, EGL_LINUX_DRM_FOURCC_EXT, static_cast<EGLint>(format),
                         EGL_DMA_BUF_PLANE0_FD_EXT, frame.dmabufFd[plane],
                         EGL_DMA_BUF_PLANE0_OFFSET_EXT, static_cast<EGLint>(frame.dmabufOffset[plane]),
                         EGL_DMA_BUF_PLANE0_PITCH_EXT, static_cast<EGLint>(frame.dmabufPitch[plane]),
                         EGL_NONE, 0, EGL_NONE, 0, EGL_NONE};
  if (modifiers_ && frame.dmabufModifier != kImpliedLayout) {
    const size_t end = std::size(attributes) - 5;
    attributes[end] = EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT;
    attributes[end + 1] = static_cast<EGLint>(frame.dmabufModifier & 0xffffffff);
    attributes[end + 2] = EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT;
    attributes[end + 3] = static_cast<EGLint>(frame.dmabufModifier >> 32);
  }
  const EGLImageKHR image =
      reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(createImage_)(display_, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes);
  if (image == EGL_NO_IMAGE_KHR) {
    const auto lastError = reinterpret_cast<PFNEGLGETERRORPROC>(SDL_EGL_GetProcAddress("eglGetError"));
    char text[128];
    std::snprintf(text, sizeof text, "%dx%d, layout 0x%016llx (EGL 0x%04x)", width, height,
                  static_cast<unsigned long long>(frame.dmabufModifier), lastError ? static_cast<unsigned>(lastError()) : 0u);
    error = text;
    return false;
  }
  if (storage_)
    reinterpret_cast<ImageTargetStorage>(setTexture_)(GL_TEXTURE_2D, image, nullptr);
  else
    reinterpret_cast<ImageTargetTexture>(setTexture_)(GL_TEXTURE_2D, image);
  reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(destroyImage_)(display_, image); // the texture keeps the memory
  return true;
}

} // namespace shard::ui
