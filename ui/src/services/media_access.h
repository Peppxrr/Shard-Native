// The parts of shard_media the services use, behind an interface, so they can
// be tested without video files. All calls block. `cancelled` is polled.
#pragma once

#include "shard/media/previews.h"
#include "shard/media/types.h"

#include <memory>

namespace shard::ui::services {

class MediaAccess {
public:
  virtual ~MediaAccess() = default;

  virtual bool probe(const std::string& path, media::MediaInfo& info, std::string& error) = 0;
  virtual bool frame(const std::string& path, double sec, int maxWidth, int maxHeight, media::Image& out,
                     std::string& error) = 0;
  // `secs` ascending.
  virtual bool frames(const std::string& path, const std::vector<double>& secs, int maxWidth, int maxHeight,
                      const std::function<void(size_t index, media::Image&&)>& onFrame, std::string& error,
                      const media::CancelFn& cancelled) = 0;
  virtual bool waveform(const std::string& path, int streamIndex, int buckets, std::vector<float>& peaks,
                        std::string& error, const media::CancelFn& cancelled) = 0;
  virtual bool saveJpeg(const media::Image& image, const std::string& path, int quality, std::string& error) = 0;
  virtual bool loadImage(const std::string& path, media::Image& out, std::string& error) = 0;
};

// Backed by shard_media.
std::unique_ptr<MediaAccess> createMediaAccess();
// False in a build without the media library: every call then fails.
bool mediaAvailable();

} // namespace shard::ui::services
