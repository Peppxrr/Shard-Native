// The capture scene: an ordered list of layers over VideoSources.
//
// SourceManager edits it from its own threads; VideoPipeline renders it. Edits
// are short and lock-protected, and take effect on the next output frame. This
// is the small part of libobs' scene model the orchestrator actually uses.
#pragma once

#include "capture/video_source.h"
#include "capture_geometry.h"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace shard {

struct LayerCrop {
  uint32_t left = 0, top = 0, right = 0, bottom = 0;
  bool operator==(const LayerCrop&) const = default;
};

struct LayerState {
  bool visible = true;   // false: not rendered and VideoSource::setVisible(false)
  bool rendered = true;  // false: source keeps running and probed, not drawn
  LayerCrop crop;
  // Canvas rectangle. An empty rectangle means "fit the whole source inside
  // the canvas", used before the first frame has a size.
  CaptureRect rect;
};

class Scene {
public:
  using LayerId = uint32_t; // 0 = none

  // New layers go on top.
  LayerId add(std::shared_ptr<VideoSource> source);
  // Waits for the render thread (one output frame) to stop using the source and
  // call releaseGpu() on it, so the caller's last reference may be destroyed on
  // the calling thread. Never call it from the render thread.
  void remove(LayerId id);
  void clear();

  void setVisible(LayerId id, bool visible);
  void setRendered(LayerId id, bool rendered);
  void setTransform(LayerId id, const LayerCrop& crop, const CaptureRect& rect);
  void moveToTop(LayerId id);
  LayerState state(LayerId id) const;

  // ---- render thread
  struct Layer {
    LayerId id = 0;
    std::shared_ptr<VideoSource> source;
    LayerState state;
  };
  // Bottom-to-top copy for one frame. The render thread clears it before
  // calling drainRemoved(), so every source in it stays alive and keeps its GPU
  // objects until the frame ends.
  void snapshot(std::vector<Layer>& out) const;
  // While true, drainRemoved() is called once per output frame; otherwise
  // remove() releases sources itself.
  void setRenderThreadRunning(bool running);
  void drainRemoved();

private:
  mutable std::mutex mutex_; // layer list and removal queue
  std::condition_variable drained_;
  std::vector<Layer> layers_;
  std::vector<VideoSource*> removed_; // kept alive by the waiting remove()
  bool renderThread_ = false;
  LayerId nextId_ = 1;
};

} // namespace shard
