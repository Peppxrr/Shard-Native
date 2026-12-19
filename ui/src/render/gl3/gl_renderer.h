// The renderer for windows made for OpenGL, on every system.
#pragma once

#include "render/renderer.h"

namespace shard::ui {

// Chooses what OpenGL windows and contexts made from now on are like. SDL's
// video part must be running.
bool prepareOpenGl();

std::unique_ptr<Renderer> createGlRenderer(const RendererOptions& options, std::string& error);

} // namespace shard::ui
