#include "capture/linux/picture_copy.h"

#include "log.h"

namespace shard::capture {

namespace {

constexpr char kVertex[] = R"GLSL(#version 440 core
void main()
{
  gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
)GLSL";

// Pixel for pixel: nothing is filtered, so a plain copy stays exact.
constexpr char kFragment[] = R"GLSL(#version 440 core
layout(binding = 0) uniform sampler2D g_texture;
layout(location = 0) uniform ivec2 g_origin;
layout(location = 1) uniform ivec2 g_stepX;
layout(location = 2) uniform ivec2 g_stepY;
layout(location = 0) out vec4 color;
void main()
{
  ivec2 at = ivec2(gl_FragCoord.xy);
  color = vec4(texelFetch(g_texture, g_origin + at.x * g_stepX + at.y * g_stepY, 0).rgb, 1.0);
}
)GLSL";

} // namespace

bool PictureCopy::ensure(GLuint& texture, uint32_t& width, uint32_t& height, uint32_t wantedWidth,
                         uint32_t wantedHeight)
{
  if (texture && width == wantedWidth && height == wantedHeight)
    return true;
  if (texture)
    gl_.DeleteTextures(1, &texture);
  texture = gl_.texture(GL_RGBA8, wantedWidth, wantedHeight);
  width = texture ? wantedWidth : 0;
  height = texture ? wantedHeight : 0;
  return texture != 0;
}

bool PictureCopy::copy(GLuint from, const FrameCopy& plan)
{
  if (!program_ && !programFailed_) {
    std::string error;
    program_ = gl_.program(kVertex, kFragment, error);
    programFailed_ = !program_;
    if (programFailed_)
      logFormat("[capture][error] %s", error.c_str());
  }
  if (!program_ || !ensure(picture_, width_, height_, plan.width, plan.height) ||
      !device_.drawInto(picture_, plan.width, plan.height))
    return false;
  gl_.UseProgram(program_);
  gl_.Uniform2i(0, plan.originX, plan.originY);
  gl_.Uniform2i(1, plan.stepX[0], plan.stepX[1]);
  gl_.Uniform2i(2, plan.stepY[0], plan.stepY[1]);
  gl_.ActiveTexture(GL_TEXTURE0);
  gl_.BindTexture(GL_TEXTURE_2D, from);
  gl_.DrawArrays(GL_TRIANGLES, 0, 3);
  gl_.BindTexture(GL_TEXTURE_2D, 0);
  return true;
}

bool PictureCopy::copy(const uint8_t* pixels, uint32_t stride, uint32_t drm, uint32_t width, uint32_t height,
                       const FrameCopy& plan)
{
  if (!ensure(upload_, uploadWidth_, uploadHeight_, width, height))
    return false;
  const bool blueFirst = drm == gpu::kDrmXrgb8888 || drm == gpu::kDrmArgb8888;
  gl_.BindTexture(GL_TEXTURE_2D, upload_);
  gl_.PixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(stride / 4));
  gl_.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                    blueFirst ? GL_BGRA : GL_RGBA, GL_UNSIGNED_BYTE, pixels);
  gl_.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  gl_.BindTexture(GL_TEXTURE_2D, 0);
  return copy(upload_, plan);
}

PictureCopy::~PictureCopy()
{
  gpu::EglDevice::Use use(device_);
  if (!use)
    return;
  for (const GLuint texture : {picture_, upload_})
    if (texture)
      gl_.DeleteTextures(1, &texture);
  if (program_)
    gl_.DeleteProgram(program_);
}

} // namespace shard::capture
