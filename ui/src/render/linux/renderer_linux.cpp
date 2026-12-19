// Linux draws with OpenGL only.
#include "render/gl3/gl_renderer.h"

#include <cstdlib>

namespace shard::ui {

namespace {

// Mesa reads this when the first context is made and has no other way to ask
// for its software renderer.
void chooseDriver(bool software)
{
  static bool set = false;
  if (software)
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);
  else if (set)
    unsetenv("LIBGL_ALWAYS_SOFTWARE");
  set = software;
}

} // namespace

bool Renderer::preparesOpenGl(const RendererOptions& options)
{
  chooseDriver(options.software);
  return prepareOpenGl();
}

std::unique_ptr<Renderer> Renderer::create(const RendererOptions& options, std::string& error)
{
  chooseDriver(options.software);
  return createGlRenderer(options, error);
}

} // namespace shard::ui
