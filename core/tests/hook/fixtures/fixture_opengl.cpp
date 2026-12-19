// OpenGL fixture.
#include "fixture.h"

#include <GL/gl.h>

namespace {

class OpenGlRenderer final : public fixture::Renderer {
public:
  ~OpenGlRenderer() override
  {
    wglMakeCurrent(nullptr, nullptr);
    if (context_)
      wglDeleteContext(context_);
  }

  bool init(HWND window, int, int, const fixture::Options&) override
  {
    dc_ = GetDC(window);
    PIXELFORMATDESCRIPTOR format = {};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 32;
    const int index = ChoosePixelFormat(dc_, &format);
    if (!index || !SetPixelFormat(dc_, index, &format))
      return false;
    context_ = wglCreateContext(dc_);
    // Without a graphics driver Windows draws OpenGL 1.1 itself. That has
    // nothing the hook could copy a picture with.
    return context_ && wglMakeCurrent(dc_, context_) && wglGetProcAddress("glBlitFramebuffer");
  }

  bool resize(int, int) override { return true; }

  bool draw(int width, int height, int phase) override
  {
    glEnable(GL_SCISSOR_TEST);
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
      const fixture::Color color = fixture::quadrantColor(quadrant, phase);
      const RECT rect = fixture::quadrantRect(quadrant, width, height);
      // GL counts rows from the bottom.
      glScissor(rect.left, height - rect.bottom, rect.right - rect.left, rect.bottom - rect.top);
      glClearColor(color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
    }
    // The hook copies with glBlitFramebuffer in the state it finds, which
    // would clip to the last quadrant.
    glDisable(GL_SCISSOR_TEST);
    return SwapBuffers(dc_);
  }

private:
  HDC dc_ = nullptr;
  HGLRC context_ = nullptr;
};

} // namespace

int wmain(int argc, wchar_t** argv)
{
  OpenGlRenderer renderer;
  return fixture::run(renderer, argc, argv);
}
