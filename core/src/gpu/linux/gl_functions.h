// The OpenGL functions Shard calls, looked up through EGL, so no libGL is
// linked and a missing one is an error message instead of a crash.
#pragma once

// Keeps Xlib out of every file that uses EGL.
#ifndef EGL_NO_PLATFORM_SPECIFIC_TYPES
#define EGL_NO_PLATFORM_SPECIFIC_TYPES
#endif
#ifndef EGL_NO_X11
#define EGL_NO_X11
#endif
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glcorearb.h>

#include <cstdint>
#include <string>

namespace shard::gpu {

// Type prefix (PFNGL<type>PROC) and name of every function.
#define SHARD_GL_FUNCTIONS(X)                          \
  X(ACTIVETEXTURE, ActiveTexture)                      \
  X(ATTACHSHADER, AttachShader)                        \
  X(BINDBUFFER, BindBuffer)                            \
  X(BINDFRAMEBUFFER, BindFramebuffer)                  \
  X(BINDSAMPLER, BindSampler)                          \
  X(BINDTEXTURE, BindTexture)                          \
  X(BINDVERTEXARRAY, BindVertexArray)                  \
  X(BLENDFUNCSEPARATE, BlendFuncSeparate)              \
  X(BUFFERSTORAGE, BufferStorage)                      \
  X(CHECKFRAMEBUFFERSTATUS, CheckFramebufferStatus)    \
  X(CLEAR, Clear)                                      \
  X(CLEARCOLOR, ClearColor)                            \
  X(CLIENTWAITSYNC, ClientWaitSync)                    \
  X(COMPILESHADER, CompileShader)                      \
  X(CREATEPROGRAM, CreateProgram)                      \
  X(CREATESHADER, CreateShader)                        \
  X(DELETEBUFFERS, DeleteBuffers)                      \
  X(DELETEFRAMEBUFFERS, DeleteFramebuffers)            \
  X(DELETEPROGRAM, DeleteProgram)                      \
  X(DELETESAMPLERS, DeleteSamplers)                    \
  X(DELETESHADER, DeleteShader)                        \
  X(DELETESYNC, DeleteSync)                            \
  X(DELETETEXTURES, DeleteTextures)                    \
  X(DELETEVERTEXARRAYS, DeleteVertexArrays)            \
  X(DISABLE, Disable)                                  \
  X(DRAWARRAYS, DrawArrays)                            \
  X(ENABLE, Enable)                                    \
  X(FENCESYNC, FenceSync)                              \
  X(FLUSH, Flush)                                      \
  X(FRAMEBUFFERTEXTURE2D, FramebufferTexture2D)        \
  X(GENBUFFERS, GenBuffers)                            \
  X(GENFRAMEBUFFERS, GenFramebuffers)                  \
  X(GENSAMPLERS, GenSamplers)                          \
  X(GENTEXTURES, GenTextures)                          \
  X(GENVERTEXARRAYS, GenVertexArrays)                  \
  X(GETERROR, GetError)                                \
  X(GETPROGRAMINFOLOG, GetProgramInfoLog)              \
  X(GETPROGRAMIV, GetProgramiv)                        \
  X(GETSHADERINFOLOG, GetShaderInfoLog)                \
  X(GETSHADERIV, GetShaderiv)                          \
  X(GETSTRING, GetString)                              \
  X(LINKPROGRAM, LinkProgram)                          \
  X(MAPBUFFERRANGE, MapBufferRange)                    \
  X(PIXELSTOREI, PixelStorei)                          \
  X(READPIXELS, ReadPixels)                            \
  X(SAMPLERPARAMETERI, SamplerParameteri)              \
  X(SHADERSOURCE, ShaderSource)                        \
  X(TEXPARAMETERI, TexParameteri)                      \
  X(TEXSTORAGE2D, TexStorage2D)                        \
  X(TEXSUBIMAGE2D, TexSubImage2D)                      \
  X(UNIFORM1F, Uniform1f)                              \
  X(UNIFORM1UI, Uniform1ui)                            \
  X(UNIFORM2FV, Uniform2fv)                            \
  X(UNIFORM2I, Uniform2i)                              \
  X(UNIFORM4FV, Uniform4fv)                            \
  X(USEPROGRAM, UseProgram)                            \
  X(VIEWPORT, Viewport)

struct GlFunctions {
#define SHARD_GL_FUNCTION(type, name) PFNGL##type##PROC name = nullptr;
  SHARD_GL_FUNCTIONS(SHARD_GL_FUNCTION)
#undef SHARD_GL_FUNCTION

  // GL_OES_EGL_image: binds an imported picture to a texture.
  using ImageTargetTexture2D = void(APIENTRYP)(GLenum target, void* image);
  ImageTargetTexture2D EGLImageTargetTexture2D = nullptr;
  // Null on drivers that cannot say whether the GPU was reset.
  PFNGLGETGRAPHICSRESETSTATUSPROC GetGraphicsResetStatus = nullptr;
  // GL_EXT_memory_object. Null without it.
  using GetUnsignedBytei = void(APIENTRYP)(GLenum target, GLuint index, GLubyte* data);
  GetUnsignedBytei GetUnsignedBytei_v = nullptr;

  // False with the name of the function the driver lacks.
  bool load(std::string& missing);

  // A linked program, or 0 with the driver's message in `error`.
  GLuint program(const char* vertex, const char* fragment, std::string& error) const;
  // An empty texture for the GPU to draw into or the CPU to fill; 0 when the
  // driver refuses.
  GLuint texture(GLenum format, uint32_t width, uint32_t height) const;
};

} // namespace shard::gpu
