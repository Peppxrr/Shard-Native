#include "gpu/linux/gl_functions.h"

#include <array>

namespace shard::gpu {

bool GlFunctions::load(std::string& missing)
{
#define SHARD_GL_FUNCTION(type, name)                                          \
  name = reinterpret_cast<PFNGL##type##PROC>(eglGetProcAddress("gl" #name));   \
  if (!name) {                                                                 \
    missing = "gl" #name;                                                      \
    return false;                                                              \
  }
  SHARD_GL_FUNCTIONS(SHARD_GL_FUNCTION)
#undef SHARD_GL_FUNCTION
  EGLImageTargetTexture2D = reinterpret_cast<ImageTargetTexture2D>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
  GetUnsignedBytei_v = reinterpret_cast<GetUnsignedBytei>(eglGetProcAddress("glGetUnsignedBytei_vEXT"));
  GetGraphicsResetStatus =
      reinterpret_cast<PFNGLGETGRAPHICSRESETSTATUSPROC>(eglGetProcAddress("glGetGraphicsResetStatus"));
  return true;
}

GLuint GlFunctions::program(const char* vertex, const char* fragment, std::string& error) const
{
  const auto compile = [&](GLenum stage, const char* source) -> GLuint {
    const GLuint shader = CreateShader(stage);
    ShaderSource(shader, 1, &source, nullptr);
    CompileShader(shader);
    GLint ok = 0;
    GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok)
      return shader;
    std::array<char, 1024> text{};
    GetShaderInfoLog(shader, static_cast<GLsizei>(text.size()), nullptr, text.data());
    error = std::string("shader: ") + text.data();
    DeleteShader(shader);
    return 0;
  };
  const GLuint vs = compile(GL_VERTEX_SHADER, vertex);
  const GLuint fs = vs ? compile(GL_FRAGMENT_SHADER, fragment) : 0;
  GLuint result = 0;
  if (vs && fs) {
    result = CreateProgram();
    AttachShader(result, vs);
    AttachShader(result, fs);
    LinkProgram(result);
    GLint ok = 0;
    GetProgramiv(result, GL_LINK_STATUS, &ok);
    if (!ok) {
      std::array<char, 1024> text{};
      GetProgramInfoLog(result, static_cast<GLsizei>(text.size()), nullptr, text.data());
      error = std::string("shader program: ") + text.data();
      DeleteProgram(result);
      result = 0;
    }
  }
  // A program keeps its shaders.
  if (vs)
    DeleteShader(vs);
  if (fs)
    DeleteShader(fs);
  return result;
}

GLuint GlFunctions::texture(GLenum format, uint32_t width, uint32_t height) const
{
  while (GetError() != GL_NO_ERROR) {
  }
  GLuint name = 0;
  GenTextures(1, &name);
  BindTexture(GL_TEXTURE_2D, name);
  TexStorage2D(GL_TEXTURE_2D, 1, format, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
  const bool ok = GetError() == GL_NO_ERROR;
  BindTexture(GL_TEXTURE_2D, 0);
  if (!ok) {
    DeleteTextures(1, &name);
    return 0;
  }
  return name;
}

} // namespace shard::gpu
