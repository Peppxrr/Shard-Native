// What the renderer needs from EGL, which is how Linux desktops give out OpenGL
// contexts. Everything is looked up through SDL, so this file builds on every
// system; where SDL uses something else, nothing here is available.
#pragma once

#include "shard/media/player.h"

#include <cstdint>
#include <string>

namespace shard::ui {

// Whether the next OpenGL context tells when the graphics card was reset. SDL
// passes that on to the other systems, but not to EGL.
void askForResetNotices(bool on);

// Pictures of the video decoder, which stay in graphics memory.
class DmaBufs {
public:
  // For the current context.
  void load();
  bool available() const { return createImage_ != nullptr; }
  // Makes the bound GL_TEXTURE_2D show one plane of an NV12 or P010 picture.
  // The texture keeps the memory; the files stay with the frame.
  bool import(const media::VideoFrame& frame, int plane, std::string& error) const;

private:
  void* display_ = nullptr;
  void* createImage_ = nullptr;
  void* destroyImage_ = nullptr;
  void* setTexture_ = nullptr;
  bool storage_ = false;   // setTexture_ is the one of GL_EXT_EGL_image_storage
  bool modifiers_ = false; // the memory layout may be named
};

} // namespace shard::ui
