// The OpenGL 3.3 functions the renderer calls, looked up through SDL, so no
// OpenGL library is linked.
#pragma once

#define GL_GLEXT_PROTOTYPES // for the types below; nothing is called by these names
#include <SDL3/SDL_opengl.h>

#include <string>

namespace shard::ui {

#define SHARD_GL_FUNCTIONS(X)                                                                                                  \
  X(ActiveTexture) X(AttachShader) X(BindBuffer) X(BindBufferBase) X(BindFramebuffer) X(BindSampler) X(BindTexture)            \
  X(BindVertexArray) X(BlendEquation) X(BlendFuncSeparate) X(BlitFramebuffer) X(BufferData) X(BufferSubData)                   \
  X(CheckFramebufferStatus) X(ClearBufferfv) X(ClientWaitSync) X(CompileShader) X(CopyTexSubImage2D) X(CreateProgram)          \
  X(CreateShader) X(DeleteBuffers) X(DeleteFramebuffers) X(DeleteProgram) X(DeleteSamplers) X(DeleteShader) X(DeleteSync)      \
  X(DeleteTextures) X(DeleteVertexArrays) X(Disable) X(DrawArrays) X(DrawElementsBaseVertex) X(Enable)                         \
  X(EnableVertexAttribArray) X(FenceSync) X(Flush) X(FramebufferTexture2D) X(GenBuffers) X(GenFramebuffers) X(GenSamplers)     \
  X(GenTextures) X(GenVertexArrays) X(GenerateMipmap) X(GetError) X(GetProgramInfoLog) X(GetProgramiv) X(GetShaderInfoLog)     \
  X(GetShaderiv) X(GetString) X(GetUniformBlockIndex) X(GetUniformLocation) X(LinkProgram) X(PixelStorei) X(ReadPixels)        \
  X(SamplerParameterfv) X(SamplerParameteri) X(Scissor) X(ShaderSource) X(TexImage2D) X(TexParameteri) X(TexSubImage2D)        \
  X(Uniform1i) X(UniformBlockBinding) X(UseProgram) X(VertexAttribPointer) X(Viewport)

struct Gl {
#define SHARD_GL_FUNCTION(name) decltype(&::gl##name) name = nullptr;
  SHARD_GL_FUNCTIONS(SHARD_GL_FUNCTION)
#undef SHARD_GL_FUNCTION
  // Null on drivers that cannot say whether the graphics card was reset.
  decltype(&::glGetGraphicsResetStatus) GetGraphicsResetStatus = nullptr;

  // For the current context. False, with the name in `missing`, if the driver
  // lacks one.
  bool load(std::string& missing);
};

} // namespace shard::ui
