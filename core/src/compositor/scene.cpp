#include "compositor/scene.h"

#include <algorithm>

namespace shard {

namespace {

template <class Layers>
auto findLayer(Layers& layers, Scene::LayerId id)
{
  return std::find_if(layers.begin(), layers.end(), [id](const Scene::Layer& layer) { return layer.id == id; });
}

} // namespace

Scene::LayerId Scene::add(std::shared_ptr<VideoSource> source)
{
  std::lock_guard<std::mutex> lock(mutex_);
  Layer layer;
  layer.id = nextId_++;
  layer.source = std::move(source);
  layers_.push_back(std::move(layer));
  return layers_.back().id;
}

void Scene::remove(LayerId id)
{
  std::shared_ptr<VideoSource> source;
  std::unique_lock<std::mutex> lock(mutex_);
  const auto it = findLayer(layers_, id);
  if (it == layers_.end())
    return;
  source = std::move(it->source);
  layers_.erase(it);
  if (renderThread_) {
    removed_.push_back(source.get());
    drained_.wait(lock, [&] { return std::find(removed_.begin(), removed_.end(), source.get()) == removed_.end(); });
    return;
  }
  lock.unlock();
  source->releaseGpu();
}

void Scene::clear()
{
  std::vector<LayerId> ids;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& layer : layers_)
      ids.push_back(layer.id);
  }
  for (const LayerId id : ids)
    remove(id);
}

void Scene::setVisible(LayerId id, bool visible)
{
  std::shared_ptr<VideoSource> source;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = findLayer(layers_, id);
    if (it == layers_.end() || it->state.visible == visible)
      return;
    it->state.visible = visible;
    source = it->source;
  }
  source->setVisible(visible); // may start or stop a capture session
}

void Scene::setRendered(LayerId id, bool rendered)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (const auto it = findLayer(layers_, id); it != layers_.end())
    it->state.rendered = rendered;
}

void Scene::setTransform(LayerId id, const LayerCrop& crop, const CaptureRect& rect)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (const auto it = findLayer(layers_, id); it != layers_.end()) {
    it->state.crop = crop;
    it->state.rect = rect;
  }
}

void Scene::moveToTop(LayerId id)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (const auto it = findLayer(layers_, id); it != layers_.end())
    std::rotate(it, it + 1, layers_.end());
}

LayerState Scene::state(LayerId id) const
{
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = findLayer(layers_, id);
  return it != layers_.end() ? it->state : LayerState{};
}

void Scene::snapshot(std::vector<Layer>& out) const
{
  std::lock_guard<std::mutex> lock(mutex_);
  out = layers_;
}

void Scene::setRenderThreadRunning(bool running)
{
  {
    std::lock_guard<std::mutex> lock(mutex_);
    renderThread_ = running;
  }
  if (!running)
    drainRemoved();
}

void Scene::drainRemoved()
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (removed_.empty())
    return;
  for (VideoSource* source : removed_)
    source->releaseGpu();
  removed_.clear();
  drained_.notify_all();
}

} // namespace shard
