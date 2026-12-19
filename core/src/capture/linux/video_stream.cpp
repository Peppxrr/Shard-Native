#include "capture/linux/video_stream.h"

#include "log.h"
#include "media/clock.h"

#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/buffers.h>
#include <spa/param/format-utils.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/video/raw.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>

#include <unistd.h>

#include <algorithm>
#include <utility>

namespace shard::capture {

namespace {

struct FormatName {
  uint32_t drm;
  spa_video_format spa;
};
// DRM names a pixel from its highest byte, PipeWire in memory order.
constexpr FormatName kFormatNames[] = {{gpu::kDrmXrgb8888, SPA_VIDEO_FORMAT_BGRx},
                                       {gpu::kDrmArgb8888, SPA_VIDEO_FORMAT_BGRA},
                                       {gpu::kDrmXbgr8888, SPA_VIDEO_FORMAT_RGBx},
                                       {gpu::kDrmAbgr8888, SPA_VIDEO_FORMAT_RGBA}};

constexpr uint32_t kMaxSide = 16384;
// More pictures per second than any recording uses cost the desktop for
// nothing.
constexpr uint32_t kMaxRate = 120;
// Room for every format with every layout a driver lists.
constexpr size_t kParamBytes = 64 * 1024;

const spa_pod* buildFormat(spa_pod_builder& b, const StreamFormat& format)
{
  const auto name = std::find_if(std::begin(kFormatNames), std::end(kFormatNames),
                                 [&](const FormatName& entry) { return entry.drm == format.drm; });
  if (name == std::end(kFormatNames))
    return nullptr;
  const spa_rectangle size{1920, 1080}, smallest{1, 1}, largest{kMaxSide, kMaxSide};
  const spa_fraction variable{0, 1}, slowest{1, 1}, fastest{kMaxRate, 1};
  spa_pod_frame frame;
  spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
  spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
                      SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format, SPA_POD_Id(name->spa), 0);
  if (!format.modifiers.empty()) {
    // The desktop picks one of the layouts. MANDATORY keeps producers that
    // only know shared memory away from this offer.
    if (format.modifiers.size() == 1) {
      spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY);
      spa_pod_builder_long(&b, static_cast<int64_t>(format.modifiers.front()));
    } else {
      spa_pod_frame choice;
      spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
      spa_pod_builder_push_choice(&b, &choice, SPA_CHOICE_Enum, 0);
      spa_pod_builder_long(&b, static_cast<int64_t>(format.modifiers.front())); // the preferred one comes first, again
      for (const uint64_t modifier : format.modifiers)
        spa_pod_builder_long(&b, static_cast<int64_t>(modifier));
      spa_pod_builder_pop(&b, &choice);
    }
  }
  spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&size, &smallest, &largest),
                      SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&variable, &variable, &fastest),
                      SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&fastest, &slowest, &fastest), 0);
  return static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame));
}

const spa_pod* buildMeta(spa_pod_builder& b, spa_meta_type type, size_t size)
{
  spa_pod_frame frame;
  spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta);
  spa_pod_builder_add(&b, SPA_PARAM_META_type, SPA_POD_Id(type), SPA_PARAM_META_size,
                      SPA_POD_Int(static_cast<int>(size)), 0);
  return static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame));
}

// A buffer that carries news about the pointer only, or a failed picture.
bool withoutPicture(const spa_buffer& buffer)
{
  if (!buffer.n_datas)
    return true;
  const spa_data& data = buffer.datas[0];
  const auto* header =
      static_cast<const spa_meta_header*>(spa_buffer_find_meta_data(&buffer, SPA_META_Header, sizeof(spa_meta_header)));
  if ((data.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) || (header && (header->flags & SPA_META_HEADER_FLAG_CORRUPTED)))
    return true;
  // DMA-BUFs may leave the size at 0.
  return data.type != SPA_DATA_DmaBuf && (!data.data || !data.chunk->size);
}

} // namespace

struct VideoStream::Listeners {
  spa_hook core{};
  spa_hook stream{};
};

struct VideoStream::Callbacks {
  static VideoStream& self(void* data) { return *static_cast<VideoStream*>(data); }

  static void coreError(void* data, uint32_t id, int, int res, const char* message)
  {
    logFormat("[capture][warn] PipeWire: %s (object %u, error %d)", message ? message : "unknown error", id, -res);
    if (id == PW_ID_CORE)
      self(data).fail("the connection broke");
  }
  static void state(void* data, pw_stream_state, pw_stream_state state, const char* error)
  {
    if (state == PW_STREAM_STATE_ERROR)
      self(data).fail(error ? error : "the stream reports an error");
    else if (state == PW_STREAM_STATE_UNCONNECTED)
      self(data).fail("the stream was disconnected");
  }
  static void param(void* data, uint32_t id, const spa_pod* param)
  {
    if (id == SPA_PARAM_Format && param)
      self(data).onFormat(param);
  }
  static void removeBuffer(void* data, pw_buffer* buffer) { self(data).onRemoveBuffer(buffer); }
  static void process(void* data) { self(data).onProcess(); }
  static void wake(void* data, uint64_t) { self(data).onWake(); }

  static const pw_core_events& core()
  {
    static const pw_core_events events = [] {
      pw_core_events e{};
      e.version = PW_VERSION_CORE_EVENTS;
      e.error = coreError;
      return e;
    }();
    return events;
  }
  static const pw_stream_events& stream()
  {
    static const pw_stream_events events = [] {
      pw_stream_events e{};
      e.version = PW_VERSION_STREAM_EVENTS;
      e.state_changed = state;
      e.param_changed = param;
      e.remove_buffer = removeBuffer;
      e.process = process;
      return e;
    }();
    return events;
  }
};

void VideoStream::fail(const char* what)
{
  // Also called while stop() takes the stream apart.
  if (!session_.load() || failed_.exchange(true))
    return;
  logFormat("[capture][warn] desktop stream ended: %s", what);
}

std::vector<const spa_pod*> VideoStream::formatParams(std::vector<uint8_t>& storage) const
{
  storage.resize(kParamBytes);
  spa_pod_builder builder;
  spa_pod_builder_init(&builder, storage.data(), static_cast<uint32_t>(storage.size()));
  std::vector<const spa_pod*> params;
  for (const auto& format : offers_.list())
    if (const spa_pod* param = buildFormat(builder, format))
      params.push_back(param);
  return params;
}

bool VideoStream::start(int fd, const PortalStream& target, const std::vector<StreamFormat>& importable)
{
  stop();
  static std::once_flag initialized;
  std::call_once(initialized, [] { pw_init(nullptr, nullptr); });

  static std::atomic<uint64_t> sessions{0};
  {
    std::lock_guard<std::mutex> lock(mutex_);
    offers_ = FormatOffers(importable);
    format_ = {};
    renegotiate_ = layoutRejected_ = false;
    running_ = true;
  }
  failed_ = false;
  session_.store(++sessions, std::memory_order_release);

  listeners_ = new Listeners();
  loop_ = pw_thread_loop_new("shard-desktop", nullptr);
  context_ = loop_ ? pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0) : nullptr;
  if (!context_ || pw_thread_loop_start(loop_) < 0) {
    ::close(fd);
    stop();
    return false;
  }
  pw_thread_loop_lock(loop_);
  wake_ = pw_loop_add_event(pw_thread_loop_get_loop(loop_), Callbacks::wake, this);
  core_ = pw_context_connect_fd(context_, fd, nullptr, 0); // owns fd from here on
  bool ok = core_ && wake_;
  if (ok) {
    pw_core_add_listener(core_, &listeners_->core, &Callbacks::core(), this);
    pw_properties* properties =
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen",
                          PW_KEY_NODE_NAME, "shard-desktop", PW_KEY_APP_NAME, "Shard", nullptr);
    // The serial is never given to another node; ids are.
    if (target.serial)
      pw_properties_setf(properties, PW_KEY_TARGET_OBJECT, "%llu", static_cast<unsigned long long>(*target.serial));
    stream_ = pw_stream_new(core_, "Shard desktop capture", properties);
    ok = stream_ != nullptr;
  }
  if (ok) {
    pw_stream_add_listener(stream_, &listeners_->stream, &Callbacks::stream(), this);
    std::vector<uint8_t> storage;
    auto params = formatParams(storage);
    // Without DONT_RECONNECT the session manager may answer a vanished desktop
    // with the next best video source, such as a webcam.
    const auto flags = static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS |
                                                    PW_STREAM_FLAG_DONT_RECONNECT);
    ok = pw_stream_connect(stream_, PW_DIRECTION_INPUT, target.serial ? PW_ID_ANY : target.nodeId, flags,
                           params.data(), static_cast<uint32_t>(params.size())) >= 0;
  }
  pw_thread_loop_unlock(loop_);
  if (!ok) {
    logLine("[capture][warn] no PipeWire stream could be opened for the desktop");
    stop();
  }
  return ok;
}

void VideoStream::stop()
{
  session_.store(0, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    running_ = false;
    latest_.reset();
    retired_.clear();
    returning_.clear();
  }
  if (loop_)
    pw_thread_loop_stop(loop_);
  if (stream_)
    pw_stream_destroy(stream_);
  if (core_)
    pw_core_disconnect(core_);
  if (wake_)
    pw_loop_destroy_source(pw_thread_loop_get_loop(loop_), wake_);
  if (context_)
    pw_context_destroy(context_);
  if (loop_)
    pw_thread_loop_destroy(loop_);
  delete listeners_;
  stream_ = nullptr;
  core_ = nullptr;
  wake_ = nullptr;
  context_ = nullptr;
  loop_ = nullptr;
  listeners_ = nullptr;
}

void VideoStream::onFormat(const spa_pod* format)
{
  uint32_t type = 0, subtype = 0;
  spa_video_info_raw info{};
  if (spa_format_parse(format, &type, &subtype) < 0 || type != SPA_MEDIA_TYPE_video ||
      subtype != SPA_MEDIA_SUBTYPE_raw || spa_format_video_raw_parse(format, &info) < 0)
    return fail("the desktop chose no usable picture format");
  const auto name = std::find_if(std::begin(kFormatNames), std::end(kFormatNames),
                                 [&](const FormatName& entry) { return entry.spa == info.format; });
  if (name == std::end(kFormatNames))
    return fail("the desktop chose an unknown pixel format");
  const bool gpuMemory = spa_pod_find_prop(format, nullptr, SPA_FORMAT_VIDEO_modifier) != nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    format_ = {name->drm, info.size.width, info.size.height, gpuMemory ? info.modifier : gpu::kModifierInvalid};
    layoutRejected_ = false;
  }

  alignas(8) uint8_t storage[2048];
  spa_pod_builder b;
  spa_pod_builder_init(&b, storage, sizeof(storage));
  const int memory = gpuMemory ? 1 << SPA_DATA_DmaBuf : (1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr);
  spa_pod_frame frame;
  spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers);
  // One is always held as the newest picture and one may still be read.
  spa_pod_builder_add(&b, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(6, 2, 16), SPA_PARAM_BUFFERS_dataType,
                      SPA_POD_CHOICE_FLAGS_Int(memory), 0);
  const spa_pod* params[] = {static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame)),
                             buildMeta(b, SPA_META_Header, sizeof(spa_meta_header)),
                             buildMeta(b, SPA_META_VideoCrop, sizeof(spa_meta_region)),
                             buildMeta(b, SPA_META_VideoTransform, sizeof(spa_meta_videotransform))};
  pw_stream_update_params(stream_, params, static_cast<uint32_t>(std::size(params)));
  logFormat("[capture] desktop stream: %s %ux%u, %s, layout 0x%llx", gpu::fourccName(name->drm).c_str(),
            info.size.width, info.size.height, gpuMemory ? "GPU memory" : "shared memory",
            static_cast<unsigned long long>(gpuMemory ? info.modifier : 0));
}

void VideoStream::onProcess()
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (!running_)
    return;
  pw_buffer* newest = nullptr;
  while (pw_buffer* buffer = pw_stream_dequeue_buffer(stream_)) {
    pw_buffer* unneeded = buffer;
    if (!withoutPicture(*buffer->buffer))
      unneeded = std::exchange(newest, buffer);
    if (unneeded)
      pw_stream_queue_buffer(stream_, unneeded);
  }
  if (!newest)
    return;
  if (latest_) {
    if (latest_->reading)
      retired_.push_back(*latest_);
    else
      pw_stream_queue_buffer(stream_, latest_->buffer);
  }
  latest_ = Held{newest, ++pictures_, false};
}

void VideoStream::onRemoveBuffer(pw_buffer* buffer)
{
  std::lock_guard<std::mutex> lock(mutex_);
  if (latest_ && latest_->buffer == buffer)
    latest_.reset();
  std::erase_if(retired_, [&](const Held& held) { return held.buffer == buffer; });
  std::erase(returning_, buffer);
}

void VideoStream::onWake()
{
  std::vector<uint8_t> storage;
  std::vector<const spa_pod*> params;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_)
      return;
    for (pw_buffer* buffer : returning_)
      pw_stream_queue_buffer(stream_, buffer);
    returning_.clear();
    if (std::exchange(renegotiate_, false))
      params = formatParams(storage);
  }
  // Takes the buffers away, which needs the mutex.
  if (!params.empty())
    pw_stream_update_params(stream_, params.data(), static_cast<uint32_t>(params.size()));
}

bool VideoStream::describe(pw_buffer* buffer, Picture& picture, gpu::DmaBufImage& image) const
{
  const spa_buffer& from = *buffer->buffer;
  picture.width = format_.width;
  picture.height = format_.height;
  picture.drm = format_.drm;
  std::optional<StreamCrop> crop;
  if (const auto* region = static_cast<const spa_meta_region*>(
          spa_buffer_find_meta_data(&from, SPA_META_VideoCrop, sizeof(spa_meta_region))))
    crop = StreamCrop{region->region.position.x, region->region.position.y, region->region.size.width,
                      region->region.size.height};
  auto transform = StreamTransform::None;
  if (const auto* turned = static_cast<const spa_meta_videotransform*>(
          spa_buffer_find_meta_data(&from, SPA_META_VideoTransform, sizeof(spa_meta_videotransform))))
    transform = static_cast<StreamTransform>(turned->transform);
  picture.copy = planFrameCopy(picture.width, picture.height, crop, transform);
  const auto* header =
      static_cast<const spa_meta_header*>(spa_buffer_find_meta_data(&from, SPA_META_Header, sizeof(spa_meta_header)));
  picture.captureUs = frameTimeUs(header ? header->pts : 0, buffer->time, mediaNowUs());

  const spa_data& first = from.datas[0];
  if (first.type != SPA_DATA_DmaBuf) {
    const uint32_t offset = std::min(first.chunk->offset, first.maxsize);
    picture.stride = static_cast<uint32_t>(std::max(first.chunk->stride, 0));
    picture.pixels = static_cast<const uint8_t*>(first.data) + offset;
    // Never read past what was mapped, whatever the other side claims.
    return picture.width && picture.height && picture.stride >= picture.width * 4 && picture.stride % 4 == 0 &&
           uint64_t{picture.stride} * (picture.height - 1) + picture.width * 4 <= first.maxsize - offset;
  }
  image.width = picture.width;
  image.height = picture.height;
  image.format = picture.drm;
  image.modifier = format_.modifier;
  for (uint32_t i = 0; i < from.n_datas && image.planeCount < gpu::kMaxDmaBufPlanes; i++) {
    const spa_data& plane = from.datas[i];
    if (plane.type != SPA_DATA_DmaBuf)
      break; // fences follow the planes
    image.planes[image.planeCount++] = {static_cast<int>(plane.fd), plane.chunk->offset,
                                        static_cast<uint32_t>(std::max(plane.chunk->stride, 0))};
  }
  picture.memory = &image;
  return true;
}

void VideoStream::read(uint64_t& seen, const std::function<Outcome(const Picture&)>& use)
{
  std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
  if (!lock || !running_ || layoutRejected_ || !latest_ || latest_->number == seen)
    return;
  Picture picture;
  gpu::DmaBufImage image;
  seen = latest_->number;
  const Outcome outcome = describe(latest_->buffer, picture, image) ? use(picture) : Outcome::Unusable;
  latest_->reading = outcome == Outcome::Reading;
  if (outcome != Outcome::Unusable)
    return;
  returning_.push_back(latest_->buffer);
  latest_.reset();
  if (picture.memory && offers_.reject(format_.drm, format_.modifier)) {
    logFormat("[capture][warn] the GPU cannot read layout 0x%llx of the desktop, asking for another one",
              static_cast<unsigned long long>(format_.modifier));
    layoutRejected_ = renegotiate_ = true;
  } else {
    fail("its pictures cannot be read");
  }
  pw_loop_signal_event(pw_thread_loop_get_loop(loop_), wake_);
}

bool VideoStream::release(uint64_t number)
{
  std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
  if (!lock)
    return false;
  if (latest_ && latest_->number == number) {
    latest_->reading = false; // kept until the next one comes
    return true;
  }
  const auto held = std::find_if(retired_.begin(), retired_.end(), [&](const Held& h) { return h.number == number; });
  if (held == retired_.end())
    return true; // went away with its stream
  returning_.push_back(held->buffer);
  retired_.erase(held);
  pw_loop_signal_event(pw_thread_loop_get_loop(loop_), wake_);
  return true;
}

} // namespace shard::capture
