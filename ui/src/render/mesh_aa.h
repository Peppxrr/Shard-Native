// Anti-aliasing for RmlUi meshes without multisampling.
//
// RmlUi tessellates rounded boxes coarsely (four points per 8px corner) and
// expects the backend to hide that with MSAA, which costs four to eight times
// the memory of every render target. Instead, rounded backgrounds and borders
// are recognised, rebuilt with enough points to be visually exact, and given a
// one pixel wide edge that fades to transparent. That yields 256 coverage
// levels with single-sampled targets.
#pragma once

#include <RmlUi/Core/Mesh.h>
#include <RmlUi/Core/Span.h>

namespace shard::ui {

// Writes the smoothed mesh to `out` and returns true, or returns false if the
// mesh only has edges that are sharp on the pixel grid and can be used as is.
bool antialiasMesh(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices, Rml::Mesh& out);

// Same mesh with a soft edge on every outline, for boxes under a rotation.
void featherOutline(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices, float width, Rml::Mesh& out);

// Points per quarter circle that keep the polygon within 1/20 pixel of the arc.
int arcPoints(float radius);

} // namespace shard::ui
