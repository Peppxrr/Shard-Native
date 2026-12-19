#include "render/mesh_aa.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace shard::ui {

namespace {

using Rml::ColourbPremultiplied;
using Rml::Vector2f;
using Rml::Vertex;

constexpr float kPi = 3.14159265f;
constexpr float kTolerance = 0.02f; // pixels; RmlUi snaps boxes to whole pixels

bool near(float a, float b) { return std::fabs(a - b) < kTolerance; }
bool near(Vector2f a, Vector2f b) { return near(a.x, b.x) && near(a.y, b.y); }

// Corners run clockwise from the top left, as in RmlUi.
struct Corner {
  Vector2f position; // where the sharp corner would be
  Vector2f radius;   // zero: sharp
  Vector2f outward;  // signs pointing away from the box
  int first = 0, last = 0; // points of the parsed outline, for their colours
};
using Outline = std::array<Corner, 4>;

struct Point {
  Vector2f position;
  ColourbPremultiplied colour;
};

// Reads a polygon as a box with four independent elliptical corners.
bool parseOutline(const std::vector<Point>& points, Outline& out)
{
  const int count = static_cast<int>(points.size());
  if (count < 4)
    return false;
  Vector2f lo = points[0].position, hi = lo;
  for (const Point& p : points) {
    lo = Rml::Math::Min(lo, p.position);
    hi = Rml::Math::Max(hi, p.position);
  }
  if (hi.x - lo.x < kTolerance || hi.y - lo.y < kTolerance)
    return false;
  const std::array<Vector2f, 4> corners = {lo, {hi.x, lo.y}, hi, {lo.x, hi.y}};
  const std::array<Vector2f, 4> outward = {Vector2f{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};

  int p = 0;
  for (int c = 0; c < 4; ++c) {
    if (p >= count)
      return false;
    Corner& corner = out[static_cast<size_t>(c)];
    corner.position = corners[static_cast<size_t>(c)];
    corner.outward = outward[static_cast<size_t>(c)];
    corner.radius = {0, 0};
    corner.first = p;
    if (near(points[static_cast<size_t>(p)].position, corner.position)) {
      // A corner between two border colours appears once per colour.
      while (p + 1 < count && near(points[static_cast<size_t>(p + 1)].position, corner.position))
        ++p;
      corner.last = p++;
      continue;
    }
    // The arc leaves the side it starts on and ends on the next one.
    const bool startsVertical = c % 2 == 0; // top left and bottom right start on a vertical side
    auto onSide = [&](Vector2f v, bool vertical) { return vertical ? near(v.x, corner.position.x) : near(v.y, corner.position.y); };
    const Vector2f start = points[static_cast<size_t>(p)].position;
    if (!onSide(start, startsVertical))
      return false;
    int q = p + 1;
    while (q < count && !onSide(points[static_cast<size_t>(q)].position, !startsVertical))
      ++q;
    if (q >= count)
      return false;
    const Vector2f end = points[static_cast<size_t>(q)].position;
    const Vector2f onVertical = startsVertical ? start : end, onHorizontal = startsVertical ? end : start;
    corner.radius = {std::fabs(onHorizontal.x - corner.position.x), std::fabs(onVertical.y - corner.position.y)};
    const Vector2f center = corner.position - corner.outward * corner.radius;
    for (int i = p + 1; i < q; ++i) {
      const Vector2f d = (points[static_cast<size_t>(i)].position - center) / corner.radius;
      if (std::fabs(d.Magnitude() - 1.f) > 0.02f)
        return false;
    }
    corner.last = q;
    p = q + 1;
  }
  return p == count;
}

// Point `t` (0..1) of a corner's arc and the direction out of the box there.
struct ArcPoint {
  Vector2f position, normal;
};
ArcPoint arcPoint(const Corner& corner, int index, float t)
{
  if (corner.radius.x <= 0 || corner.radius.y <= 0)
    return {corner.position, corner.outward}; // mitred, so both sides move by the full offset
  const float angle = (static_cast<float>(index) + 2 + t) * 0.5f * kPi;
  const Vector2f unit(std::cos(angle), std::sin(angle));
  const Vector2f center = corner.position - corner.outward * corner.radius;
  return {center + unit * corner.radius, (unit / corner.radius).Normalise()};
}

ColourbPremultiplied scaled(ColourbPremultiplied c, float factor)
{
  auto channel = [factor](Rml::byte v) { return static_cast<Rml::byte>(std::lround(static_cast<float>(v) * factor)); };
  return {channel(c.red), channel(c.green), channel(c.blue), channel(c.alpha)};
}

ColourbPremultiplied mixed(ColourbPremultiplied a, ColourbPremultiplied b, float t)
{
  auto channel = [t](Rml::byte x, Rml::byte y) {
    return static_cast<Rml::byte>(std::lround(static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * t));
  };
  return {channel(a.red, b.red), channel(a.green, b.green), channel(a.blue, b.blue), channel(a.alpha, b.alpha)};
}

// Texture coordinates of a background are a linear function of the position.
struct UvMap {
  Vector2f origin, scale;
  Vector2f at(Vector2f p) const { return origin + p * scale; }
};

class Builder {
public:
  explicit Builder(Rml::Mesh& mesh) : mesh_(mesh) {}

  int vertex(Vector2f position, ColourbPremultiplied colour, Vector2f uv = {})
  {
    Vertex v;
    v.position = position;
    v.colour = colour;
    v.tex_coord = uv;
    mesh_.vertices.push_back(v);
    return static_cast<int>(mesh_.vertices.size()) - 1;
  }
  void triangle(int a, int b, int c) { mesh_.indices.insert(mesh_.indices.end(), {a, b, c}); }
  void quad(int a, int b, int c, int d)
  {
    triangle(a, b, c);
    triangle(c, b, d);
  }

private:
  Rml::Mesh& mesh_;
};

void emitBackground(Builder& build, const Outline& outline, ColourbPremultiplied colour, const UvMap& uv, bool underBorder)
{
  std::vector<std::pair<int, int>> ring;
  for (int c = 0; c < 4; ++c) {
    const Corner& corner = outline[static_cast<size_t>(c)];
    const float radius = std::max(corner.radius.x, corner.radius.y);
    const int points = radius > 0 ? arcPoints(radius) : 1;
    for (int i = 0; i < points; ++i) {
      const float t = points > 1 ? static_cast<float>(i) / static_cast<float>(points - 1) : 0.f;
      const ArcPoint a = arcPoint(corner, c, t);
      // The border is blended over the background with its own soft edge. Let
      // the background continue under it on the arc, or the page behind would
      // show through the seam.
      const float grow = underBorder && points > 1 ? 0.5f * std::sin(kPi * t) : 0.f;
      const Vector2f inside = a.position + a.normal * (grow - 0.5f), outside = a.position + a.normal * (grow + 0.5f);
      ring.emplace_back(build.vertex(inside, colour, uv.at(inside)), build.vertex(outside, {0, 0, 0, 0}, uv.at(outside)));
    }
  }
  const int count = static_cast<int>(ring.size());
  for (int i = 1; i + 1 < count; ++i)
    build.triangle(ring[0].first, ring[static_cast<size_t>(i) + 1].first, ring[static_cast<size_t>(i)].first);
  for (int i = 0; i < count; ++i) {
    const auto a = ring[static_cast<size_t>(i)], b = ring[static_cast<size_t>((i + 1) % count)];
    build.quad(a.first, b.first, a.second, b.second);
  }
}

void emitBorder(Builder& build, const Outline& outer, const Outline& inner, const std::vector<Point>& outerPoints)
{
  std::vector<std::array<int, 4>> ring;
  for (int c = 0; c < 4; ++c) {
    const Corner &o = outer[static_cast<size_t>(c)], &in = inner[static_cast<size_t>(c)];
    const ColourbPremultiplied from = outerPoints[static_cast<size_t>(o.first)].colour,
                               to = outerPoints[static_cast<size_t>(o.last)].colour;
    const float radius = std::max(o.radius.x, o.radius.y);
    const int points = radius > 0 ? arcPoints(radius) : (from != to ? 2 : 1);
    for (int i = 0; i < points; ++i) {
      const float t = points > 1 ? static_cast<float>(i) / static_cast<float>(points - 1) : 0.f;
      const ColourbPremultiplied colour = mixed(from, to, t);
      const ArcPoint a = arcPoint(o, c, t), b = arcPoint(in, c, t);
      Vector2f outerSolid = a.position - a.normal * 0.5f, innerSolid = b.position + b.normal * 0.5f;
      ColourbPremultiplied solid = colour;
      const Vector2f across = a.position - b.position;
      const float width = points > 1 && radius > 0 ? across.Magnitude() : std::max(std::fabs(across.x), std::fabs(across.y));
      if (width < 0.99f) {
        // Thinner than a pixel: one line down the middle with the right coverage.
        outerSolid = innerSolid = (a.position + b.position) * 0.5f;
        solid = scaled(colour, width);
      } else if (across.DotProduct(a.normal) < 1.f) {
        outerSolid = innerSolid = (a.position + b.position) * 0.5f;
      }
      ring.push_back({build.vertex(a.position + a.normal * 0.5f, {0, 0, 0, 0}), build.vertex(outerSolid, solid),
                      build.vertex(innerSolid, solid), build.vertex(b.position - b.normal * 0.5f, {0, 0, 0, 0})});
    }
  }
  const size_t count = ring.size();
  for (size_t i = 0; i < count; ++i) {
    const auto &a = ring[i], &b = ring[(i + 1) % count];
    for (size_t row = 0; row < 3; ++row)
      build.quad(a[row + 1], b[row + 1], a[row], b[row]);
  }
}

// Walks the index patterns of RmlUi's background and border generator.
class Parser {
public:
  Parser(Rml::Span<const Vertex> vertices, Rml::Span<const int> indices) : vertices_(vertices), indices_(indices) {}

  bool done() const { return i_ == static_cast<int>(indices_.size()); }

  bool background(Outline& outline, ColourbPremultiplied& colour, UvMap& uv)
  {
    const int base = v_;
    int triangles = 0;
    while (is(i_ + 3 * triangles, base, base + triangles + 2, base + triangles + 1))
      ++triangles;
    const int count = triangles + 2;
    if (triangles < 2 || base + count > static_cast<int>(vertices_.size()))
      return false;
    std::vector<Point> points;
    for (int i = 0; i < count; ++i)
      points.push_back({at(base + i).position, at(base + i).colour});
    colour = points[0].colour;
    for (const Point& p : points)
      if (p.colour != colour)
        return false;
    if (!parseOutline(points, outline) || !fitUv(base, count, uv))
      return false;
    v_ += count;
    i_ += 3 * triangles;
    return true;
  }

  bool border(Outline& outer, Outline& inner, std::vector<Point>& outerPoints)
  {
    const int start = v_, total = static_cast<int>(vertices_.size()), end = static_cast<int>(indices_.size());
    if (i_ >= end || index(i_) != start)
      return false;
    std::vector<Point> innerPoints;
    auto addInner = [&](const Vertex& v) {
      if (innerPoints.empty() || !near(innerPoints.back().position, v.position))
        innerPoints.push_back({v.position, v.colour});
    };
    outerPoints.clear();
    int v = v_, i = i_;
    for (;;) {
      if (v + 1 >= total)
        return false;
      int lastInner = v;
      if (is(i, v, v + 2, v + 1) && i + 3 < end && index(i + 3) == v) {
        // Wide border on a small radius: a fan between the arc and one point.
        int triangles = 1;
        while (i + 3 * triangles + 2 < end && index(i + 3 * triangles + 2) == v + 1 + triangles &&
               index(i + 3 * triangles - 2) == v + 1 + triangles)
          ++triangles;
        const int arc = triangles + 1;
        if (v + arc + 2 > total || index(i + 3 * (triangles - 1) + 1) != v + arc + 1)
          return false;
        addInner(at(v));
        for (int k = 0; k + 1 < arc; ++k)
          outerPoints.push_back({at(v + 1 + k).position, at(v + 1 + k).colour});
        outerPoints.push_back({at(v + arc + 1).position, at(v + arc + 1).colour});
        lastInner = v + arc;
        v += arc + 2;
        i += 3 * triangles;
      } else {
        addInner(at(v));
        outerPoints.push_back({at(v + 1).position, at(v + 1).colour});
        v += 2;
      }
      if (i + 5 < end && index(i) == lastInner) {
        const int next = index(i + 1);
        if (!is(i, lastInner, next, lastInner + 1) || !is(i + 3, lastInner + 1, next, next + 1))
          return false;
        i += 6;
        if (next == start)
          break;
        if (next != v)
          return false;
      } else if (v + 1 >= total || !near(at(v).position, at(lastInner).position) ||
                 !near(at(v + 1).position, at(lastInner + 1).position)) {
        return false; // not a colour change in a sharp corner
      }
    }
    if (innerPoints.size() > 1 && near(innerPoints.front().position, innerPoints.back().position))
      innerPoints.pop_back();
    if (!parseOutline(outerPoints, outer) || !parseOutline(innerPoints, inner))
      return false;
    v_ = v;
    i_ = i;
    return true;
  }

private:
  int index(int i) const { return indices_[static_cast<size_t>(i)]; }
  const Vertex& at(int v) const { return vertices_[static_cast<size_t>(v)]; }
  bool is(int i, int a, int b, int c) const
  {
    return i + 2 < static_cast<int>(indices_.size()) && index(i) == a && index(i + 1) == b && index(i + 2) == c;
  }
  bool fitUv(int base, int count, UvMap& uv) const
  {
    int x0 = base, x1 = base, y0 = base, y1 = base;
    for (int i = base; i < base + count; ++i) {
      if (at(i).position.x < at(x0).position.x) x0 = i;
      if (at(i).position.x > at(x1).position.x) x1 = i;
      if (at(i).position.y < at(y0).position.y) y0 = i;
      if (at(i).position.y > at(y1).position.y) y1 = i;
    }
    uv.scale = {(at(x1).tex_coord.x - at(x0).tex_coord.x) / (at(x1).position.x - at(x0).position.x),
                (at(y1).tex_coord.y - at(y0).tex_coord.y) / (at(y1).position.y - at(y0).position.y)};
    uv.origin = {at(x0).tex_coord.x - at(x0).position.x * uv.scale.x, at(y0).tex_coord.y - at(y0).position.y * uv.scale.y};
    // Gradients use pixel coordinates, images 0..1: judge the error relative to the range.
    const float allowed = 0.002f * std::max({1.f, std::fabs(uv.scale.x) * (at(x1).position.x - at(x0).position.x),
                                             std::fabs(uv.scale.y) * (at(y1).position.y - at(y0).position.y)});
    for (int i = base; i < base + count; ++i) {
      const Vector2f e = uv.at(at(i).position) - at(i).tex_coord;
      if (std::fabs(e.x) > allowed || std::fabs(e.y) > allowed)
        return false;
    }
    return true;
  }

  Rml::Span<const Vertex> vertices_;
  Rml::Span<const int> indices_;
  int v_ = 0, i_ = 0;
};

bool isRound(const Outline& outline)
{
  return std::any_of(outline.begin(), outline.end(), [](const Corner& c) { return c.radius.x > 0 && c.radius.y > 0; });
}

struct Edge {
  int a, b;        // as used by the triangle, so the mesh is on a known side
  Vector2f normal; // out of the mesh
  bool onGrid;
};

// Edges used by exactly one triangle. Vertices at the same place count as one.
std::vector<Edge> outlineEdges(Rml::Span<const Vertex> vertices, Rml::Span<const int> indices)
{
  std::unordered_map<uint64_t, int> places;
  std::vector<int> place(vertices.size());
  for (size_t i = 0; i < vertices.size(); ++i) {
    const auto x = static_cast<uint32_t>(std::lround(vertices[i].position.x * 64)),
               y = static_cast<uint32_t>(std::lround(vertices[i].position.y * 64));
    place[i] = places.try_emplace(static_cast<uint64_t>(x) << 32 | y, static_cast<int>(i)).first->second;
  }
  auto key = [&](int a, int b) {
    const auto p = static_cast<uint64_t>(place[static_cast<size_t>(a)]), q = static_cast<uint64_t>(place[static_cast<size_t>(b)]);
    return std::min(p, q) << 32 | std::max(p, q);
  };
  std::unordered_map<uint64_t, int> uses;
  for (size_t t = 0; t + 2 < indices.size(); t += 3)
    for (size_t e = 0; e < 3; ++e)
      ++uses[key(indices[t + e], indices[t + (e + 1) % 3])];

  std::vector<Edge> edges;
  for (size_t t = 0; t + 2 < indices.size(); t += 3) {
    for (size_t e = 0; e < 3; ++e) {
      const int a = indices[t + e], b = indices[t + (e + 1) % 3], c = indices[t + (e + 2) % 3];
      if (uses[key(a, b)] != 1)
        continue;
      const Vector2f pa = vertices[static_cast<size_t>(a)].position, d = vertices[static_cast<size_t>(b)].position - pa;
      const float length = d.Magnitude();
      if (length < 1e-4f)
        continue;
      Vector2f n(d.y / length, -d.x / length);
      if (n.DotProduct(vertices[static_cast<size_t>(c)].position - pa) > 0)
        n = -n;
      edges.push_back({a, b, n, near(d.x, 0) || near(d.y, 0)});
    }
  }
  return edges;
}

} // namespace

int arcPoints(float radius)
{
  const float half = std::acos(std::max(0.f, 1.f - 0.05f / std::max(radius, 0.1f)));
  return std::clamp(static_cast<int>(std::ceil(0.25f * kPi / half)) + 1, 3, 64);
}

void featherOutline(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices, float width, Rml::Mesh& out)
{
  out.vertices.assign(vertices.begin(), vertices.end());
  out.indices.assign(indices.begin(), indices.end());
  Builder build(out);
  for (const Edge& e : outlineEdges(vertices, indices)) {
    const Vertex &a = vertices[static_cast<size_t>(e.a)], &b = vertices[static_cast<size_t>(e.b)];
    const int c = build.vertex(a.position + e.normal * width, {0, 0, 0, 0}, a.tex_coord);
    const int d = build.vertex(b.position + e.normal * width, {0, 0, 0, 0}, b.tex_coord);
    build.quad(e.a, e.b, c, d);
  }
}

bool antialiasMesh(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices, Rml::Mesh& out)
{
  // Quads (text, images, plain boxes) are the overwhelming majority.
  if (vertices.size() <= 4 || indices.size() <= 6)
    return false;

  out.vertices.clear();
  out.indices.clear();
  Builder build(out);
  Parser parser(vertices, indices);
  bool round = false, parsed = true;
  while (!parser.done()) {
    Outline fill, outer, inner;
    ColourbPremultiplied colour;
    UvMap uv{};
    std::vector<Point> outerPoints;
    const bool hasFill = parser.background(fill, colour, uv);
    const bool hasBorder = parser.border(outer, inner, outerPoints);
    if (!hasFill && !hasBorder) {
      parsed = false;
      break;
    }
    round = round || (hasFill && isRound(fill)) || (hasBorder && isRound(outer));
    if (hasFill)
      emitBackground(build, fill, colour, uv, hasBorder);
    if (hasBorder)
      emitBorder(build, outer, inner, outerPoints);
  }
  if (parsed)
    return round;

  // Anything else, such as a border on three sides: soften what is not aligned
  // with the pixel grid and leave the rest.
  out.vertices.assign(vertices.begin(), vertices.end());
  out.indices.assign(indices.begin(), indices.end());
  bool touched = false;
  for (const Edge& e : outlineEdges(vertices, indices)) {
    if (e.onGrid)
      continue;
    const Vertex &a = vertices[static_cast<size_t>(e.a)], &b = vertices[static_cast<size_t>(e.b)];
    const int c = build.vertex(a.position + e.normal, {0, 0, 0, 0}, a.tex_coord);
    const int d = build.vertex(b.position + e.normal, {0, 0, 0, 0}, b.tex_coord);
    build.quad(e.a, e.b, c, d);
    touched = true;
  }
  return touched;
}

} // namespace shard::ui
