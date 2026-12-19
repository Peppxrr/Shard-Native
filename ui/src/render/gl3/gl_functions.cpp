#include "render/gl3/gl_functions.h"

#include <SDL3/SDL_video.h>

namespace shard::ui {

bool Gl::load(std::string& missing)
{
#define SHARD_GL_FUNCTION(name)                                                                                                \
  this->name = reinterpret_cast<decltype(this->name)>(SDL_GL_GetProcAddress("gl" #name));                                      \
  if (!this->name) {                                                                                                           \
    missing = "gl" #name;                                                                                                      \
    return false;                                                                                                              \
  }
  SHARD_GL_FUNCTIONS(SHARD_GL_FUNCTION)
#undef SHARD_GL_FUNCTION
  // Some drivers return a pointer for functions they do not have.
  const char* status = SDL_GL_ExtensionSupported("GL_KHR_robustness")   ? "glGetGraphicsResetStatus"
                       : SDL_GL_ExtensionSupported("GL_ARB_robustness") ? "glGetGraphicsResetStatusARB"
                                                                        : nullptr;
  GetGraphicsResetStatus = status ? reinterpret_cast<decltype(GetGraphicsResetStatus)>(SDL_GL_GetProcAddress(status)) : nullptr;
  return true;
}

} // namespace shard::ui
