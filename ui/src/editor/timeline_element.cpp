#include "editor/timeline_element.h"

#include "editor/timeline_scale.h"
#include "widgets/dom.h"

#include <RmlUi/Core/SystemInterface.h>
#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/ElementInstancer.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/FontEngineInterface.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/MeshUtilities.h>
#include <RmlUi/Core/Property.h>
#include <RmlUi/Core/PropertyIdSet.h>
#include <RmlUi/Core/RenderManager.h>
#include <RmlUi/Core/TextShapingContext.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace shard::ui::editor {

namespace {

using Rml::Vector2f;

constexpr Rml::EventId kInput[] = {
    Rml::EventId::Mousedown, Rml::EventId::Mousemove, Rml::EventId::Mouseup,    Rml::EventId::Mouseout,
    Rml::EventId::Dragstart, Rml::EventId::Drag,      Rml::EventId::Dragend,    Rml::EventId::Mousescroll,
    Rml::EventId::Keydown,   Rml::EventId::Keyup,
};

constexpr size_t kMostStills = 240;
constexpr size_t kMostWaveTiles = 160;

// Like the other scroll bars, see runtime/scroll_bars.h.
constexpr double kBarsStay = 1, kBarsIn = 0.1, kBarsOut = 0.35;

// The Theme API tokens, in the order of TimelineElement::Colour.
constexpr const char* kTokens[] = {
    "--timeline-bg",     "--timeline-track-bg", "--stroke-2",     "--timeline-ruler-bg", "--fg-3",     "--stroke-3",
    "--timeline-handle", "--timeline-playhead", "--timeline-cut", "--fg-4",              "--stroke-3",
};
constexpr const char* kProbeTag = "shard-timeline-part";
constexpr const char* kComponent = "data-shard-component";
constexpr const char* kSlot = "data-shard-slot";
constexpr const char* kCauses[] = {"gpu_starved", "render_stall", "encoder_overloaded"};

const Rml::ColourbPremultiplied kClear(0, 0);

float rounded(double value) { return static_cast<float>(std::round(value)); }

// Made like the background of an element, because the renderer recognises
// those and leaves them alone. Anything else is searched for slanted edges to
// smooth, which costs milliseconds for a waveform.
void quad(Rml::Mesh& mesh, double left, double top, double right, double bottom, Rml::ColourbPremultiplied colour)
{
  if (right > left && bottom > top)
    Rml::MeshUtilities::GenerateBackground(
        mesh,
        Rml::RenderBox({static_cast<float>(right - left), static_cast<float>(bottom - top)},
                       {static_cast<float>(left), static_cast<float>(top)}, {0, 0, 0, 0}, {0, 0, 0, 0}),
        colour);
}

void fillBox(Rml::Mesh& mesh, Vector2f at, Vector2f size, const Rml::CornerSizes& radius, Rml::ColourbPremultiplied colour)
{
  if (size.x > 0 && size.y > 0)
    Rml::MeshUtilities::GenerateBackground(mesh, Rml::RenderBox(size, at, {0, 0, 0, 0}, radius), colour);
}

// The border, which lies inside the box. Sides without a colour show `bare`.
void frameBox(Rml::Mesh& mesh, Vector2f at, Vector2f size, const PartStyle& style, Rml::ColourbPremultiplied bare = kClear,
              float strength = 1)
{
  const auto& [top, right, bottom, left] = style.border;
  const Vector2f inner = size - Vector2f(left + right, top + bottom);
  if (inner.x <= 0 || inner.y <= 0)
    return;
  Rml::ColourbPremultiplied lines[4];
  for (size_t i = 0; i < 4; ++i)
    lines[i] = style.lines[i].alpha > 0 ? style.lines[i].ToPremultiplied(strength * style.opacity) : bare;
  Rml::MeshUtilities::GenerateBackgroundBorder(mesh, Rml::RenderBox(inner, at, style.border, style.radius), kClear, lines);
}

Rml::CornerSizes corners(float radius) { return {radius, radius, radius, radius}; }
float largest(const std::array<float, 4>& sizes) { return *std::max_element(sizes.begin(), sizes.end()); }

// Paints what lies outside a round corner, because pictures only come with
// square ones. `x` and `y` point from the corner into the box.
void coverCorner(Rml::Mesh& mesh, Vector2f corner, float x, float y, float radius, Rml::ColourbPremultiplied colour)
{
  constexpr int kSteps = 5;
  const auto vertex = [&](Vector2f position) {
    Rml::Vertex v;
    v.position = position;
    v.colour = colour;
    v.tex_coord = {0, 0};
    mesh.vertices.push_back(v);
    return static_cast<int>(mesh.vertices.size()) - 1;
  };
  const int centre = vertex(corner);
  int before = -1;
  for (int i = 0; i <= kSteps; ++i) {
    const float angle = static_cast<float>(i) / kSteps * 1.5707963f;
    const int at = vertex(corner + Vector2f(x * radius * (1 - std::sin(angle)), y * radius * (1 - std::cos(angle))));
    if (before >= 0)
      mesh.indices.insert(mesh.indices.end(), {centre, before, at});
    before = at;
  }
}

} // namespace

// A hidden child of the timeline. It keeps what the style sheets say about it
// and tells when that changes, so drawing never has to ask RmlUi.
class StyleProbe final : public Rml::Element {
public:
  explicit StyleProbe(const Rml::String& tag) : Element(tag) {}

  const PartStyle& style() const { return style_; }
  std::function<void()> changed;

protected:
  void OnPropertyChange(const Rml::PropertyIdSet& ids) override
  {
    Element::OnPropertyChange(ids);
    const auto& computed = GetComputedValues();
    PartStyle style;
    style.background = computed.background_color();
    style.text = computed.color();
    style.lines = {computed.border_top_color(), computed.border_right_color(), computed.border_bottom_color(),
                   computed.border_left_color()};
    style.border = {computed.border_top_width(), computed.border_right_width(), computed.border_bottom_width(),
                    computed.border_left_width()};
    // The computed radii are cut to whole pixels instead of rounded.
    constexpr Rml::PropertyId kRadii[] = {Rml::PropertyId::BorderTopLeftRadius, Rml::PropertyId::BorderTopRightRadius,
                                          Rml::PropertyId::BorderBottomRightRadius, Rml::PropertyId::BorderBottomLeftRadius};
    for (size_t i = 0; i < 4; ++i)
      if (const Rml::Property* radius = GetProperty(kRadii[i]))
        style.radius[i] = std::round(ResolveLength(radius->GetNumericValue()));
    style.opacity = computed.opacity();
    // Others change too, such as the mouse cursor, which is inherited.
    if (style == style_)
      return;
    style_ = style;
    if (changed)
      changed();
  }

private:
  PartStyle style_;
};

TimelineElement::TimelineElement(const Rml::String& tag) : Element(tag)
{
  static_assert(std::size(kTokens) == ColourCount);
  SetProperty(Rml::PropertyId::Drag, Rml::Property(Rml::Style::Drag::Drag));
  // Listeners rather than default actions: RmlUi has none for the wheel.
  input_.owner = this;
  for (const Rml::EventId id : kInput)
    AddEventListener(id, &input_);
  AddEventListener("contextmenu", &input_);
}

TimelineElement::~TimelineElement()
{
  for (const Rml::EventId id : kInput)
    RemoveEventListener(id, &input_);
  RemoveEventListener("contextmenu", &input_);
}

void TimelineElement::registerTag()
{
  static Rml::ElementInstancerGeneric<TimelineElement> instancer;
  static Rml::ElementInstancerGeneric<StyleProbe> probes;
  Rml::Factory::RegisterElementInstancer("shard-timeline", &instancer);
  Rml::Factory::RegisterElementInstancer(kProbeTag, &probes);
}

// --- media ---------------------------------------------------------------------

void TimelineElement::setPeaks(PeakMap peaks)
{
  peaks_ = std::move(peaks);
  waves_.clear();
  mixRevision_ = -1;
  stale_ = true;
}

void TimelineElement::setDroppedFrames(std::vector<contract::ClipLagSegment> segments)
{
  dropped_ = std::move(segments);
  stale_ = true;
}

void TimelineElement::addStill(double time, const media::Image& image)
{
  const size_t bytes = static_cast<size_t>(std::max(0, image.width)) * static_cast<size_t>(std::max(0, image.height)) * 4;
  if (bytes == 0 || image.bgra.size() < bytes)
    return;
  auto rgba = std::make_shared<std::vector<Rml::byte>>(bytes);
  for (size_t i = 0; i < bytes; i += 4) {
    (*rgba)[i] = image.bgra[i + 2];
    (*rgba)[i + 1] = image.bgra[i + 1];
    (*rgba)[i + 2] = image.bgra[i];
    (*rgba)[i + 3] = 255;
  }
  Picture still;
  still.size = {image.width, image.height};
  still.rgba = std::move(rgba);
  stills_[std::llround(time * 1000)] = std::move(still);
  if (stills_.size() > kMostStills) {
    // The view works on source time, so "far" is measured from what its middle
    // shows.
    double middle = control_.timeAt(control_.width() / 2);
    const std::vector<Clip>& clips = control_.state().video;
    if (const Clip* clip = clipAt(clips, middle))
      middle += clip->sourceStart - clip->timelineStart;
    const auto distance = [&](long long key) { return std::abs(static_cast<double>(key) / 1000 - middle); };
    stills_.erase(distance(stills_.begin()->first) > distance(stills_.rbegin()->first) ? stills_.begin()
                                                                                      : std::prev(stills_.end()));
  }
  stale_ = true;
}

void TimelineElement::clearStills()
{
  stills_.clear();
  stale_ = true;
}

TimelineElement::Picture* TimelineElement::nearestStill(double time)
{
  if (stills_.empty())
    return nullptr;
  const long long key = std::llround(time * 1000);
  auto after = stills_.lower_bound(key);
  if (after == stills_.end())
    return &std::prev(after)->second;
  if (after != stills_.begin() && key - std::prev(after)->first < after->first - key)
    --after;
  return &after->second;
}

// --- pointer ---------------------------------------------------------------------

Pointer TimelineElement::pointer(const Rml::Event& event) const
{
  const Vector2f at = Vector2f(event.GetParameter("mouse_x", 0.f), event.GetParameter("mouse_y", 0.f)) -
                      const_cast<TimelineElement*>(this)->GetAbsoluteOffset(Rml::BoxArea::Border);
  return {at.x, at.y, event.GetParameter("alt_key", 0) != 0, event.GetParameter("shift_key", 0) != 0};
}

void TimelineElement::hover(const Pointer& at)
{
  last_ = at;
  if (at.x >= 0)
    showBars();
  const Hit hit = control_.active() ? hover_ : control_.hit(at.x, at.y);
  const auto isEdge = [](const Hit& h) { return h.area == Hit::Area::Start || h.area == Hit::Area::End; };
  if ((isEdge(hit) || isEdge(hover_)) &&
      (hit.area != hover_.area || hit.clip != hover_.clip || hit.track != hover_.track))
    stale_ = true; // its handle appears or goes away
  hover_ = hit;
  const char* cursor = isEdge(hit) ? "ew-resize" : control_.moving() ? "move" : "default";
  if (cursor_ != cursor) {
    cursor_ = cursor;
    SetProperty("cursor", cursor);
  }

  int dropped = -1;
  if (!control_.active() && at.y >= control_.metrics().ruler && !control_.lanes().empty() &&
      at.y < control_.metrics().ruler + control_.lanes().front().height - control_.scrollY()) {
    const double slack = 3 * control_.metrics().scale;
    for (const LagSpan& span : lagSpans(control_.state(), dropped_))
      if (at.x >= control_.xOf(span.time.start) - slack && at.x <= control_.xOf(span.time.end) + slack)
        dropped = static_cast<int>(span.segment);
  }
  if (dropped != hoverDropped_) {
    hoverDropped_ = dropped;
    if (onDroppedFrames)
      onDroppedFrames(dropped);
  }
}

void TimelineElement::handle(Rml::Event& event)
{
  if (event.GetTargetElement() != this)
    return;
  using Rml::EventId;
  const int button = event.GetParameter("button", 0);
  switch (event.GetId()) {
  case EventId::Mousedown:
    if (button == 0) {
      control_.press(pointer(event));
      hover(pointer(event));
    } else if (button == 1 && !control_.active()) {
      const Pointer at = pointer(event);
      const Hit hit = control_.hit(at.x, at.y);
      if (!hit.clip.empty() && control_.onSelect)
        control_.onSelect({owningTrack(control_.state(), hit.track), hit.clip});
    }
    break;
  case EventId::Mousemove:
    if (!control_.active())
      hover(pointer(event));
    break;
  case EventId::Dragstart:
  case EventId::Drag:
    control_.move(pointer(event));
    hover(pointer(event));
    break;
  case EventId::Mouseup:
  case EventId::Dragend:
    if (button == 0) {
      control_.release(pointer(event));
      hover(pointer(event));
    }
    break;
  case EventId::Mouseout:
    hover({-1, -1});
    break;
  case EventId::Mousescroll: {
    control_.wheel(event.GetParameter("wheel_delta_x", 0.f), event.GetParameter("wheel_delta_y", 0.f), pointer(event),
                   event.GetParameter("ctrl_key", 0) != 0);
    hover(pointer(event));
    event.StopPropagation();
    break;
  }
  case EventId::Keydown:
  case EventId::Keyup: {
    const int key = event.GetParameter("key_identifier", 0);
    if (key == Rml::Input::KI_ESCAPE && control_.active())
      control_.cancel();
    else
      control_.modifiers(event.GetParameter("alt_key", 0) != 0, event.GetParameter("shift_key", 0) != 0);
    break;
  }
  default:
    if (event.GetType() == "contextmenu")
      menu(event);
    break;
  }
}

void TimelineElement::menu(const Rml::Event& event)
{
  if (control_.active() || !onMenu)
    return;
  Hit hit;
  if (event.GetParameters().count("button")) {
    const Pointer at = pointer(event);
    hit = control_.hit(at.x, at.y);
  } else if (const auto& selection = control_.state().selection) {
    // From the keyboard it is about the selected clip, wherever the mouse is.
    hit = {Hit::Area::Clip, selection->track, selection->clip};
  }
  if (hit.area != Hit::Area::None)
    onMenu(hit, {event.GetParameter("mouse_x", 0.f), event.GetParameter("mouse_y", 0.f)});
}

// --- style ------------------------------------------------------------------------

StyleProbe* TimelineElement::addProbe(Rml::Element& parent, const char* hook, const char* name)
{
  Rml::ElementPtr element = GetOwnerDocument()->CreateElement(kProbeTag);
  auto* probe = static_cast<StyleProbe*>(element.get());
  probe->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::None));
  probe->changed = [this] { stale_ = true; };
  if (hook)
    probe->SetAttribute(hook, name);
  parent.AppendChild(std::move(element), false);
  return probe;
}

TimelineElement::ClipProbes TimelineElement::addClipProbes(Rml::Element& parent, const char* name)
{
  ClipProbes probes{};
  for (size_t look = 0; look < probes.size(); ++look) {
    probes[look] = addProbe(parent, kComponent, name);
    probes[look]->SetAttribute("data-selected", look == Selected ? "true" : "false");
    probes[look]->SetAttribute("data-linked-selected", look == Linked ? "true" : "false");
  }
  return probes;
}

void TimelineElement::updateProbes()
{
  if (!swatches_[0]) {
    for (size_t i = 0; i < swatches_.size(); ++i) {
      swatches_[i] = addProbe(*this, nullptr, nullptr);
      swatches_[i]->SetProperty("color", Rml::String("var(") + kTokens[i] + ")");
    }
    segments_ = addClipProbes(*this, "timeline-segment");
    for (size_t look = 0; look < mixes_.size(); ++look)
      mixes_[look] = addProbe(*segments_[look], kSlot, "timeline-audio-mix");
    audioOnly_ = addProbe(*this, kSlot, "timeline-audio-only");
    snapGuide_ = addProbe(*this, kSlot, "timeline-snap-guide");
    exportRange_ = addProbe(*this, kSlot, "timeline-export-range");
    for (size_t i = 0; i < droppedFrames_.size(); ++i) {
      droppedFrames_[i] = addProbe(*this, kSlot, "timeline-lag");
      droppedFrames_[i]->SetAttribute("data-shard-state", kCauses[i]);
    }
  }
  if (probedVersion_ == control_.version())
    return;
  probedVersion_ = control_.version();
  const State& state = control_.state();
  for (size_t lane = 1; lane < control_.lanes().size(); ++lane) {
    while (tracks_.size() < lane) {
      StyleProbe* row = addProbe(*this, kComponent, "audio-track");
      tracks_.push_back({row, addClipProbes(*row, "audio-clip")});
    }
    const AudioTrack* track = findAudio(state, control_.lanes()[lane].track);
    if (!track)
      continue;
    StyleProbe* row = tracks_[lane - 1].row;
    const auto flag = [&](const char* name, bool on) { dom::attribute(row, name, on ? "true" : "false"); };
    flag("data-selected", state.selection && state.selection->track == track->info.streamIndex);
    flag("data-muted", track->muted);
    flag("data-included", track->included);
    dom::attribute(row, "data-colour", std::to_string(colourSlot(track->info) + 1));
  }
}

Rml::ColourbPremultiplied TimelineElement::colour(Colour which) const
{
  const PartStyle& style = swatches_[which]->style();
  return style.text.ToPremultiplied(style.opacity);
}

const PartStyle& TimelineElement::clipStyle(const ClipBox& box, bool mix) const
{
  const size_t look = box.selected ? Selected : box.grouped ? Linked : Plain;
  return (box.lane > 0 ? tracks_[box.lane - 1].clips : mix ? mixes_ : segments_)[look]->style();
}

const PartStyle& TimelineElement::droppedStyle(const std::string& cause) const
{
  const auto found = std::find(std::begin(kCauses), std::end(kCauses), cause);
  return droppedFrames_[found != std::end(kCauses) ? static_cast<size_t>(found - std::begin(kCauses)) : 0]->style();
}

Rml::ColourbPremultiplied TimelineElement::ground(size_t lane) const
{
  if (lane == 0)
    return colour(LaneFill);
  const PartStyle& style = tracks_[lane - 1].row->style();
  return style.background.ToPremultiplied(style.opacity);
}

void TimelineElement::OnUpdate()
{
  Element::OnUpdate();
  // The probes are updated after this, so what they change is drawn at once.
  if (GetOwnerDocument())
    updateProbes();

  const double now = Rml::GetSystemInterface()->GetElapsedTime();
  const bool wanted = control_.scrolling() || now < barsUntil_;
  const double passed = now - std::exchange(barsAt_, now);
  barsShown_ = std::clamp(barsShown_ + (wanted ? passed / kBarsIn : -passed / kBarsOut), 0.0, 1.0);
  if (GetContext() && (wanted ? barsShown_ < 1 : barsShown_ > 0))
    GetContext()->RequestNextUpdate(0);
  else if (GetContext() && wanted && !control_.scrolling())
    GetContext()->RequestNextUpdate(barsUntil_ - now);
}

void TimelineElement::showBars()
{
  const double now = Rml::GetSystemInterface()->GetElapsedTime();
  if (now >= barsUntil_ && barsShown_ == 0)
    barsAt_ = now; // nothing was drawn for a while
  barsUntil_ = now + kBarsStay;
}

void TimelineElement::OnPropertyChange(const Rml::PropertyIdSet& changed)
{
  Element::OnPropertyChange(changed);
  if (changed.Contains(Rml::PropertyId::FontSize) || changed.Contains(Rml::PropertyId::FontFamily))
    stale_ = true;
}

// --- drawing ---------------------------------------------------------------------

void TimelineElement::OnRender()
{
  Rml::RenderManager* manager = GetRenderManager();
  const Vector2f size = GetBox().GetSize(Rml::BoxArea::Padding).Round();
  if (!manager || !GetContext() || !swatches_[0] || size.x < 1 || size.y < 1)
    return;
  const double scale = GetContext()->GetDensityIndependentPixelRatio();
  if (size.x != control_.width() || size.y != control_.height() || scale != control_.metrics().scale)
    control_.resize(size.x, size.y, scale);
  updateProbes(); // there has to be one for every lane, even if the edit changed since the update
  const Rml::FontFaceHandle face = GetFontFaceHandle();
  const int fontVersion = face ? Rml::GetFontEngineInterface()->GetVersion(face) : 0;
  if (stale_ || builtVersion_ != control_.version() || fontVersion != fontVersion_) {
    stale_ = false;
    builtVersion_ = control_.version();
    build(*manager);
    // Drawing new characters may have started another version.
    fontVersion_ = face ? Rml::GetFontEngineInterface()->GetVersion(face) : 0;
  }
  const Vector2f at = GetAbsoluteOffset(Rml::BoxArea::Border).Round();
  for (const Part& part : parts_)
    part.geometry.Render(at, part.texture);
  if (const double x = control_.xOf(control_.playhead()); x >= 0 && x <= size.x)
    playhead_.Render(at + Vector2f(rounded(x), 0));
  if (barsShown_ > 0) {
    buildBars(*manager);
    bars_.Render(at);
  }
}

void TimelineElement::add(Rml::RenderManager& manager, Rml::Mesh&& mesh, Rml::Texture texture)
{
  if (mesh)
    parts_.push_back({manager.MakeGeometry(std::move(mesh)), texture});
}

float TimelineElement::addText(Rml::RenderManager& manager, const std::string& text, float x, float middle,
                               Rml::ColourbPremultiplied colour, float room)
{
  const Rml::FontFaceHandle face = GetFontFaceHandle();
  if (!face)
    return 0;
  Rml::FontEngineInterface& fonts = *Rml::GetFontEngineInterface();
  const auto& computed = GetComputedValues();
  const Rml::TextShapingContext shaping{computed.language(), computed.direction(), computed.font_kerning(), 0.f};
  const float width = static_cast<float>(fonts.GetStringWidth(face, text, shaping));
  if (width > room)
    return width;
  const Rml::FontMetrics& metrics = fonts.GetFontMetrics(face);
  const float baseline = std::round(middle + (metrics.ascent - metrics.descent) / 2);
  Rml::TexturedMeshList meshes;
  fonts.GenerateString(manager, face, {}, text, {std::round(x), baseline}, colour, 1.f, shaping, meshes);
  for (Rml::TexturedMesh& mesh : meshes)
    add(manager, std::move(mesh.mesh), mesh.texture);
  return width;
}

// What lies far outside the view is cut off, because such large coordinates lose
// precision. Border and corners of the cut stay out of sight.
TimelineElement::Area TimelineElement::area(double left, double right, double top, double bottom, const PartStyle& style) const
{
  const double spare = std::max(8 * control_.metrics().scale, static_cast<double>(largest(style.border) + largest(style.radius)));
  left = std::max(left, -spare);
  right = std::min(right, control_.width() + spare);
  return {{static_cast<float>(left), rounded(top)}, {static_cast<float>(right - left), rounded(bottom - top)}};
}

void TimelineElement::build(Rml::RenderManager& manager)
{
  parts_.clear();
  const TimelineMetrics& sizes = control_.metrics();
  const double width = control_.width(), height = control_.height();
  const double line = std::max(1.0, std::round(sizes.scale));

  Rml::Mesh rows;
  quad(rows, 0, 0, width, height, colour(Background));
  for (size_t i = 0; i < control_.lanes().size(); ++i) {
    const Lane& lane = control_.lanes()[i];
    const double top = sizes.ruler + lane.top - control_.scrollY();
    if (i > 0) {
      const PartStyle& style = tracks_[i - 1].row->style();
      const Area row = area(0, width, top, top + lane.height, style);
      fillBox(rows, row.at, row.size, style.radius, ground(i));
      frameBox(rows, row.at, row.size, style);
      continue;
    }
    quad(rows, 0, top, width, top + lane.height, colour(LaneFill));
    quad(rows, 0, top + lane.height - line, width, top + lane.height, colour(Line));
  }
  add(manager, std::move(rows));
  buildClips(manager);
  buildRuler(manager);

  Rml::Mesh front;
  // The strip below the lanes also hides what is scrolled behind it.
  quad(front, 0, height - sizes.bar, width, height, colour(Background));
  if (const auto guide = control_.guide()) {
    const PartStyle& style = snapGuide_->style();
    const double x = rounded(control_.xOf(*guide)), thick = style.border[3];
    quad(front, x - thick / 2, sizes.ruler, x + thick / 2, height - sizes.bar, style.lines[3].ToPremultiplied(style.opacity));
  }
  add(manager, std::move(front));
  buildPlayhead(manager);
}

// Where there is no video the export is black. The gaps say whether something
// is heard there.
void TimelineElement::buildGaps(Rml::RenderManager& manager, double top, double bottom, Batches& waves)
{
  const bool mix = control_.lanes().front().mix;
  const std::vector<TimeRange> sound = audibleRanges(control_.state());
  for (const TimeRange& gap : videoGaps(control_.state())) {
    const double left = std::round(control_.xOf(gap.start)), right = std::round(control_.xOf(gap.end));
    const double from = std::max(0.0, left), to = std::min(control_.width(), right);
    if (to <= from)
      continue;
    const bool heard = std::any_of(sound.begin(), sound.end(), [&](const TimeRange& range) {
      return range.start < gap.end - 0.01 && range.end > gap.start + 0.01;
    });
    Rml::Mesh mesh;
    if (heard) {
      const PartStyle& style = audioOnly_->style();
      const Area box = area(left, right, top, bottom, style);
      fillBox(mesh, box.at, box.size, style.radius, style.background.ToPremultiplied(style.opacity));
      frameBox(mesh, box.at, box.size, style);
    } else {
      quad(mesh, from, top, to, bottom, colour(Gap));
    }
    add(manager, std::move(mesh));
    if (heard && mix)
      for (const TimeRange& range : sound) {
        ClipBox box;
        box.left = std::round(control_.xOf(std::max(range.start, gap.start)));
        box.right = std::round(control_.xOf(std::min(range.end, gap.end)));
        box.top = bandTop(top, bottom);
        box.bottom = bottom;
        const PartStyle& style = mixes_[Plain]->style();
        if (box.right > box.left)
          buildWave(box, true, style.text.ToPremultiplied(style.opacity), waves);
      }
    const double inset = 8 * control_.metrics().scale;
    const PartStyle& text = (heard ? audioOnly_ : swatches_[GapText])->style();
    const double middle = (top + (heard && mix ? bandTop(top, bottom) : bottom)) / 2;
    addText(manager, heard ? "Audio only" : "Black", static_cast<float>(from + inset), static_cast<float>(middle),
            text.text.ToPremultiplied(text.opacity), static_cast<float>(to - from - 2 * inset));
  }
}

void TimelineElement::buildClips(Rml::RenderManager& manager)
{
  const TimelineMetrics& sizes = control_.metrics();
  const State& state = control_.state();
  const double width = control_.width(), scale = sizes.scale;
  if (mixRevision_ != state.revision) {
    mixRevision_ = state.revision;
    mixReference_ = mixReference(state, peaks_);
  }

  const Lane& video = control_.lanes().front();
  const double videoTop = sizes.ruler + video.top - control_.scrollY() + sizes.inset;
  const double videoBottom = videoTop + video.height - 2 * sizes.inset;
  ++frame_;
  Batches mixes;
  buildGaps(manager, videoTop, videoBottom, mixes);

  std::vector<ClipBox> boxes = control_.boxes();
  Rml::Mesh grounds, covers;
  Batches waves;
  for (ClipBox& box : boxes) {
    box.left = std::round(box.left);
    box.right = std::max(box.left + 2, std::round(box.right));
    const PartStyle& style = clipStyle(box);
    const Rml::ColourbPremultiplied background = style.background.ToPremultiplied(style.opacity);
    if (box.lane == 0) {
      quad(grounds, std::max(0.0, box.left), box.top, std::min(width, box.right), box.bottom, background);
      continue;
    }
    const Area shown = area(box.left, box.right, box.top, box.bottom, style);
    // Without a background of its own a clip has a tint of its waveform.
    fillBox(grounds, shown.at, shown.size, style.radius,
            background.alpha > 0 ? background : style.text.ToPremultiplied(style.opacity * (box.dragged ? 0.24f : 0.15f)));
    buildWave(box, false, style.text.ToPremultiplied(style.opacity), waves);
  }
  add(manager, std::move(grounds));
  addBatches(manager, waves);

  std::vector<double> missing;
  // One mesh per picture: at a low zoom many small clips show the same one.
  Batches pictures;
  for (const ClipBox& box : boxes)
    if (box.lane == 0)
      buildStills(box, missing, pictures);
  addBatches(manager, pictures);
  if (video.mix) {
    Rml::Mesh bands;
    for (const ClipBox& box : boxes) {
      ClipBox band = box;
      band.top = bandTop(box.top, box.bottom);
      const PartStyle& style = clipStyle(box, true);
      const Area shown = area(band.left, band.right, band.top, band.bottom, style);
      fillBox(bands, shown.at, shown.size, style.radius, style.background.ToPremultiplied(style.opacity));
      frameBox(bands, shown.at, shown.size, style);
      buildWave(band, true, style.text.ToPremultiplied(style.opacity), mixes);
    }
    add(manager, std::move(bands));
  }
  addBatches(manager, mixes);
  // The least recently used go once there are many.
  while (waves_.size() > kMostWaveTiles)
    waves_.erase(std::min_element(waves_.begin(), waves_.end(), [](const auto& a, const auto& b) {
      return a.second.used < b.second.used;
    }));

  for (const ClipBox& box : boxes) {
    if (box.lane != 0)
      continue;
    const PartStyle& style = clipStyle(box);
    const float radius = largest(style.radius);
    if (box.right - box.left < 4 * radius)
      continue;
    const float left = static_cast<float>(box.left), top = static_cast<float>(box.top);
    const float right = static_cast<float>(box.right), bottom = static_cast<float>(box.bottom);
    const auto cover = [&](size_t corner, Vector2f at, float x, float y) {
      if (const float size = std::min(style.radius[corner], (bottom - top) / 2); size > 0)
        coverCorner(covers, at, x, y, size, ground(box.lane));
    };
    if (left > -radius) {
      cover(0, {left, top}, 1, 1);
      cover(3, {left, bottom}, 1, -1);
    }
    if (right < static_cast<float>(width) + radius) {
      cover(1, {right, top}, -1, 1);
      cover(2, {right, bottom}, -1, -1);
    }
  }
  add(manager, std::move(covers));
  if (!missing.empty() && onStillsWanted)
    onStillsWanted(missing);

  Rml::Mesh marks;
  for (const LagSpan& span : lagSpans(state, dropped_)) {
    const double left = std::round(control_.xOf(span.time.start));
    const double right = std::max(left + std::round(2 * scale), std::round(control_.xOf(span.time.end)));
    const PartStyle& style = droppedStyle(dropped_[span.segment].cause);
    const Area mark = area(left, right, videoBottom - std::round(4 * scale), videoBottom, style);
    fillBox(marks, mark.at, mark.size, style.radius, style.background.ToPremultiplied(style.opacity));
    frameBox(marks, mark.at, mark.size, style);
  }
  add(manager, std::move(marks));

  Rml::Mesh outlines;
  for (const ClipBox& box : boxes) {
    const PartStyle& style = clipStyle(box);
    const auto [at, size] = area(box.left, box.right, box.top, box.bottom, style);
    // Clips that only go along with the selected one stand back a little.
    // Without a border there is a line in the colour behind the clips, so that
    // neighbours stay apart.
    frameBox(outlines, at, size, style, ground(box.lane), box.grouped ? 0.7f : 1);
    const bool hovered = hover_.clip == box.clip.id && hover_.track == box.track && !box.clip.id.empty();
    for (const Hit::Area edge : {Hit::Area::Start, Hit::Area::End}) {
      if ((!box.selected && !(hovered && hover_.area == edge)) || size.x < 24 * scale)
        continue;
      const float bar = rounded(3 * scale), tall = std::round(size.y * 0.42f), gap = rounded(4 * scale);
      const float x = edge == Hit::Area::Start ? at.x + gap : at.x + size.x - gap - bar;
      fillBox(outlines, {x, std::round(at.y + (size.y - tall) / 2)}, {bar, tall}, corners(bar / 2), colour(Handle));
    }
  }
  add(manager, std::move(outlines));
}

void TimelineElement::buildStills(const ClipBox& box, std::vector<double>& missing, Batches& batches)
{
  double aspect = 16.0 / 9;
  if (!stills_.empty())
    aspect = static_cast<double>(stills_.begin()->second.size.x) / stills_.begin()->second.size.y;
  const double tileWidth = std::max(8.0, std::round((box.bottom - box.top) * aspect));
  const std::vector<FilmTile> tiles = filmTiles(box.clip, box.left, control_.pxPerSecond(), tileWidth, 0, control_.width(),
                                                control_.state().duration);
  for (const FilmTile& tile : tiles) {
    if (!stills_.contains(std::llround(tile.time * 1000)))
      missing.push_back(tile.time);
    Picture* still = nearestStill(tile.time);
    if (!still)
      continue;
    const double left = std::round(tile.left), right = std::min(std::round(tile.right), box.right);
    if (right <= left)
      continue;
    Rml::MeshUtilities::GenerateQuad(
        batch(batches, still), {static_cast<float>(left), rounded(box.top)},
        {static_cast<float>(right - left), rounded(box.bottom) - rounded(box.top)},
        Rml::Colourb(255, 255, 255).ToPremultiplied(clipStyle(box).opacity),
        {static_cast<float>(tile.cropLeft), 0}, {static_cast<float>(tile.cropRight), 1});
  }
}

TimelineElement::Picture* TimelineElement::waveTile(const ClipBox& box, bool mix, long long index, int height)
{
  const State& state = control_.state();
  const double pxPerSecond = control_.pxPerSecond();
  const auto found = peaks_.find(box.track);
  const Peaks* peaks = mix || found == peaks_.end() ? nullptr : found->second.get();
  if (!mix && !peaks)
    return nullptr;
  const WaveKey key{mix ? kVideo : box.track, mix ? state.revision : -1, peaks, pxPerSecond, index, height};
  auto [entry, added] = waves_.try_emplace(key);
  Picture& tile = entry->second;
  tile.used = frame_;
  if (!added)
    return &tile;

  const double from = static_cast<double>(index) * kWaveTile / pxPerSecond;
  std::vector<float> columns = mix ? mixColumns(state, peaks_, from, 1 / pxPerSecond, kWaveTile)
                                   : waveColumns(*peaks, from, 1 / pxPerSecond, kWaveTile);
  if (mix)
    for (float& column : columns)
      column = std::min(1.f, column / mixReference_);
  // White with the coverage as alpha; the vertex colour paints it. The
  // envelope is mirrored around the middle, and silence is a thin line.
  const double half = height / 2.0, loudest = std::max(1.0, half - 3 * control_.metrics().scale);
  const double quietest = 0.5 * std::max(1.0, std::round(control_.metrics().scale));
  auto rgba = std::make_shared<std::vector<Rml::byte>>(static_cast<size_t>(kWaveTile) * static_cast<size_t>(height) * 4);
  for (int x = 0; x < kWaveTile; ++x) {
    const double reach = std::max(quietest, columns[static_cast<size_t>(x)] * loudest);
    for (int y = 0; y < height; ++y) {
      const double cover = std::clamp(reach - std::abs(y + 0.5 - half) + 0.5, 0.0, 1.0);
      const auto value = static_cast<Rml::byte>(std::lround(cover * 255));
      std::fill_n(rgba->begin() + (static_cast<ptrdiff_t>(y) * kWaveTile + x) * 4, 4, value);
    }
  }
  tile.size = {kWaveTile, height};
  tile.rgba = std::move(rgba);
  return &tile;
}

void TimelineElement::buildWave(const ClipBox& box, bool mix, Rml::ColourbPremultiplied fill, Batches& batches)
{
  const double pxPerSecond = control_.pxPerSecond();
  // Tiles are fixed to the recording, or to the timeline for the mix, so
  // scrolling and trimming only uncover new ones.
  // Whole pixels, or neighbouring tiles would overlap by a fraction and show a seam.
  const double origin = std::round(mix ? control_.xOf(0) : box.left - box.clip.sourceStart * pxPerSecond);
  const int height = static_cast<int>(std::round(box.bottom - box.top));
  if (height < 2)
    return;
  for (const GridTile& grid :
       gridTiles(origin, kWaveTile, std::max(box.left, 0.0), std::min(box.right, control_.width()))) {
    Picture* tile = waveTile(box, mix, grid.index, height);
    if (!tile)
      return;
    Rml::MeshUtilities::GenerateQuad(batch(batches, tile),
                                     {static_cast<float>(grid.left), rounded(box.top)},
                                     {static_cast<float>(grid.right - grid.left), static_cast<float>(height)}, fill,
                                     {static_cast<float>(grid.cropLeft), 0}, {static_cast<float>(grid.cropRight), 1});
  }
}

Rml::Mesh& TimelineElement::batch(Batches& batches, Picture* picture)
{
  const auto found =
      std::find_if(batches.begin(), batches.end(), [&](const auto& entry) { return entry.first == picture; });
  return found != batches.end() ? found->second : batches.emplace_back(picture, Rml::Mesh()).second;
}

void TimelineElement::addBatches(Rml::RenderManager& manager, Batches& batches)
{
  for (auto& [picture, mesh] : batches) {
    if (!picture->texture)
      picture->texture = manager.MakeCallbackTexture(
          [rgba = picture->rgba, size = picture->size](const Rml::CallbackTextureInterface& texture) {
            return texture.GenerateTexture(*rgba, size);
          });
    add(manager, std::move(mesh), picture->texture);
  }
  batches.clear();
}

void TimelineElement::buildRuler(Rml::RenderManager& manager)
{
  const TimelineMetrics& sizes = control_.metrics();
  const double width = control_.width(), line = std::max(1.0, std::round(sizes.scale));
  const TimeRange range = exportRange(control_.state());
  Rml::Mesh mesh;
  quad(mesh, 0, 0, width, sizes.ruler, colour(RulerGround));
  quad(mesh, 0, sizes.ruler - line, width, sizes.ruler, colour(Line));

  const std::vector<RulerTick> ticks =
      rulerTicks(control_.length(), control_.pxPerSecond(), control_.timeAt(0), control_.timeAt(width));
  for (const RulerTick& tick : ticks) {
    const double x = std::round(control_.xOf(tick.time));
    const double top = tick.label.empty() ? sizes.ruler - std::round(7 * sizes.scale) : 0;
    quad(mesh, x, top, x + line, sizes.ruler, colour(Tick));
  }
  if (range.duration() > 0) {
    const PartStyle& style = exportRange_->style();
    const Area bar = area(std::round(control_.xOf(range.start)), std::round(control_.xOf(range.end)),
                          sizes.ruler - std::round(3 * sizes.scale), sizes.ruler, style);
    fillBox(mesh, bar.at, bar.size, style.radius, style.background.ToPremultiplied(style.opacity));
    frameBox(mesh, bar.at, bar.size, style);
  }
  add(manager, std::move(mesh));
  for (const RulerTick& tick : ticks)
    if (!tick.label.empty())
      addText(manager, tick.label, static_cast<float>(std::round(control_.xOf(tick.time)) + 6 * sizes.scale),
              static_cast<float>(sizes.ruler / 2 - sizes.scale), colour(TickText));
}

double TimelineElement::bandTop(double top, double bottom) { return bottom - std::round((bottom - top) * 0.4); }

void TimelineElement::buildBars(Rml::RenderManager& manager)
{
  const TimelineMetrics& sizes = control_.metrics();
  const double strip = sizes.bar;
  const bool held = control_.scrolling();
  const auto over = [&](Hit::Area area) { return hover_.area == area; };
  const PartStyle& style = swatches_[Thumb]->style();
  const float strength = static_cast<float>(barsShown_) * style.opacity;
  Rml::Mesh mesh;
  if (const auto thumb = control_.thumbX()) {
    const float thick = rounded((held || over(Hit::Area::ScrollBar) ? 6 : 4) * sizes.scale);
    fillBox(mesh, {rounded(thumb->at), rounded(control_.height() - strip / 2 - thick / 2)}, {rounded(thumb->length), thick},
            corners(thick / 2), style.text.ToPremultiplied(strength));
  }
  if (const auto thumb = control_.thumbY()) {
    const float thick = rounded((held || over(Hit::Area::ScrollBarY) ? 6 : 4) * sizes.scale);
    fillBox(mesh, {rounded(control_.width() - strip / 2 - thick / 2), rounded(thumb->at)}, {thick, rounded(thumb->length)},
            corners(thick / 2), style.text.ToPremultiplied(strength));
  }
  bars_ = mesh ? manager.MakeGeometry(std::move(mesh)) : Rml::Geometry();
}

void TimelineElement::buildPlayhead(Rml::RenderManager& manager)
{
  const TimelineMetrics& sizes = control_.metrics();
  const float line = rounded(std::max(1.0, 2 * sizes.scale)), head = rounded(10 * sizes.scale);
  const float bottom = static_cast<float>(control_.height() - sizes.bar), ruler = static_cast<float>(sizes.ruler);
  Rml::Mesh mesh;
  fillBox(mesh, {-std::floor(head / 2), rounded(4 * sizes.scale)}, {head, ruler - rounded(8 * sizes.scale)},
          corners(rounded(2 * sizes.scale)), colour(Playhead));
  quad(mesh, -std::floor(line / 2), ruler - rounded(6 * sizes.scale), -std::floor(line / 2) + line, bottom, colour(Playhead));
  playhead_ = manager.MakeGeometry(std::move(mesh));
}

} // namespace shard::ui::editor
