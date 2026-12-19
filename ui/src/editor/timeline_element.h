// <shard-timeline>: draws a TimelineControl and feeds it the pointer. The tag
// takes its font from the style sheet and most colours from the --timeline-*
// tokens of the Theme API. Only what is visible becomes geometry, and it is
// built again only when more than the playhead moved.
//
// The clips and the other parts with a hook in the Theme API are not elements.
// For each there are hidden elements instead, one per state, that carry the
// hook and nothing else. The style sheets apply to those, and the drawn parts
// look like them.
#pragma once

#include "editor/timeline_control.h"
#include "editor/timeline_picture.h"
#include "shard/media/previews.h"

#include <RmlUi/Core/CallbackTexture.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/Geometry.h>
#include <RmlUi/Core/RenderBox.h>

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace shard::ui::editor {

// What the style sheets say about one part. Sides and corners in the order of
// CSS: from the top, or the top left corner, clockwise.
struct PartStyle {
  Rml::Colourb background{0, 0, 0, 0}, text;
  std::array<Rml::Colourb, 4> lines{};
  Rml::EdgeSizes border{};
  Rml::CornerSizes radius{};
  float opacity = 1; // the timeline's own included
  bool operator==(const PartStyle&) const = default;
};
class StyleProbe;

class TimelineElement final : public Rml::Element {
public:
  explicit TimelineElement(const Rml::String& tag);
  ~TimelineElement() override;

  // Makes the tag known to RmlUi. Call before a document uses it.
  static void registerTag();

  TimelineControl& control() { return control_; }

  void setPeaks(PeakMap peaks);
  void setDroppedFrames(std::vector<contract::ClipLagSegment> segments);
  // Adds a still of the source. Stills far from the view are forgotten when
  // there are many.
  void addStill(double time, const media::Image& image);
  void clearStills();
  // Source seconds for which the view has no still yet, after it changed.
  std::function<void(const std::vector<double>& times)> onStillsWanted;
  // A right click or the menu key. The clip it is about is selected by then.
  std::function<void(const Hit& hit, Rml::Vector2f at)> onMenu;
  // The index of the dropped-frame span under the pointer, or -1.
  std::function<void(int segment)> onDroppedFrames;

  // Scrolls while something is dragged past the side. True: call again.
  bool tick(double seconds) { return control_.tick(seconds); }

protected:
  void OnUpdate() override;
  void OnRender() override;
  void OnPropertyChange(const Rml::PropertyIdSet& changed) override;

private:
  // Parts without a hook have a colour of their own.
  enum Colour { Background, LaneFill, Line, RulerGround, TickText, Tick, Handle, Playhead, Gap, GapText, Thumb, ColourCount };
  enum ClipLook { Plain, Selected, Linked, ClipLookCount };
  using ClipProbes = std::array<StyleProbe*, ClipLookCount>;
  struct TrackProbes {
    StyleProbe* row = nullptr;
    ClipProbes clips{};
  };
  // Where a box is drawn.
  struct Area {
    Rml::Vector2f at, size;
  };
  struct Part {
    Rml::Geometry geometry;
    Rml::Texture texture;
  };
  // A picture made here: a still of the video or a piece of a waveform. The
  // pixels stay, because the renderer may ask for them again.
  struct Picture {
    Rml::Vector2i size;
    std::shared_ptr<const std::vector<Rml::byte>> rgba;
    Rml::CallbackTexture texture;
    unsigned used = 0;
  };
  struct WaveKey {
    Track track;
    int revision; // the mix changes with every edit
    const Peaks* peaks;
    double pxPerSecond;
    long long index;
    int height;
    auto operator<=>(const WaveKey&) const = default;
  };
  using Batches = std::vector<std::pair<Picture*, Rml::Mesh>>;
  static constexpr int kWaveTile = 256; // pixels

  StyleProbe* addProbe(Rml::Element& parent, const char* hook, const char* name);
  ClipProbes addClipProbes(Rml::Element& parent, const char* name);
  void updateProbes();
  Rml::ColourbPremultiplied colour(Colour which) const;
  // With `mix` of the audio that is drawn in the clip.
  const PartStyle& clipStyle(const ClipBox& box, bool mix = false) const;
  const PartStyle& droppedStyle(const std::string& cause) const;
  // What is behind the clips of a lane.
  Rml::ColourbPremultiplied ground(size_t lane) const;
  Area area(double left, double right, double top, double bottom, const PartStyle& style) const;
  void build(Rml::RenderManager& manager);
  void buildClips(Rml::RenderManager& manager);
  // The sound of gaps goes to `waves` when the video lane has the audio in it.
  void buildGaps(Rml::RenderManager& manager, double top, double bottom, Batches& waves);
  void buildStills(const ClipBox& box, std::vector<double>& missing, Batches& batches);
  void buildWave(const ClipBox& box, bool mix, Rml::ColourbPremultiplied fill, Batches& batches);
  Picture* waveTile(const ClipBox& box, bool mix, long long index, int height);
  Rml::Mesh& batch(Batches& batches, Picture* picture);
  void addBatches(Rml::RenderManager& manager, Batches& batches);
  void buildRuler(Rml::RenderManager& manager);
  void buildPlayhead(Rml::RenderManager& manager);
  void buildBars(Rml::RenderManager& manager);
  // The scroll bars appear while the pointer moves here or something scrolls.
  void showBars();
  // The part of the video lane at the bottom that shows the audio.
  static double bandTop(double top, double bottom);
  void add(Rml::RenderManager& manager, Rml::Mesh&& mesh, Rml::Texture texture = {});
  // Returns the width. Nothing is drawn when it is wider than `room`.
  float addText(Rml::RenderManager& manager, const std::string& text, float x, float middle,
                Rml::ColourbPremultiplied colour, float room = 1e6f);
  Picture* nearestStill(double time);
  struct Input final : Rml::EventListener {
    TimelineElement* owner = nullptr;
    void ProcessEvent(Rml::Event& event) override { owner->handle(event); }
  };
  void handle(Rml::Event& event);
  void menu(const Rml::Event& event);
  Pointer pointer(const Rml::Event& event) const;
  void hover(const Pointer& at);

  TimelineControl control_;
  Input input_;
  PeakMap peaks_;
  float mixReference_ = 1;
  int mixRevision_ = -1;
  std::vector<contract::ClipLagSegment> dropped_;
  std::map<long long, Picture> stills_; // by source milliseconds
  std::map<WaveKey, Picture> waves_;
  unsigned frame_ = 0;

  // Children of this element.
  std::array<StyleProbe*, ColourCount> swatches_{};
  ClipProbes segments_{}, mixes_{};
  std::vector<TrackProbes> tracks_; // by lane, without the video lane
  StyleProbe* audioOnly_ = nullptr;
  StyleProbe* snapGuide_ = nullptr;
  StyleProbe* exportRange_ = nullptr;
  std::array<StyleProbe*, 3> droppedFrames_{}; // by cause
  unsigned probedVersion_ = 0;
  std::vector<Part> parts_;
  Rml::Geometry playhead_, bars_;
  double barsShown_ = 0; // 0 to 1
  double barsUntil_ = 0, barsAt_ = 0; // seconds
  Hit hover_;
  Pointer last_;
  int hoverDropped_ = -1;
  std::string cursor_;
  unsigned builtVersion_ = 0;
  int fontVersion_ = -1;
  bool stale_ = true;
};

} // namespace shard::ui::editor
