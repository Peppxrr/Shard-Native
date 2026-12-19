#include "services/media_access.h"

namespace shard::ui::services {

#ifdef SHARD_HAS_MEDIA

namespace {

class SharedMedia final : public MediaAccess {
public:
  bool probe(const std::string& path, media::MediaInfo& info, std::string& error) override
  {
    return media::probe(path, info, error);
  }
  bool frame(const std::string& path, double sec, int maxWidth, int maxHeight, media::Image& out,
             std::string& error) override
  {
    return media::extractFrame(path, sec, maxWidth, maxHeight, out, error);
  }
  bool frames(const std::string& path, const std::vector<double>& secs, int maxWidth, int maxHeight,
              const std::function<void(size_t, media::Image&&)>& onFrame, std::string& error,
              const media::CancelFn& cancelled) override
  {
    return media::extractFrames(path, secs, maxWidth, maxHeight, onFrame, error, cancelled);
  }
  bool waveform(const std::string& path, int streamIndex, int buckets, std::vector<float>& peaks, std::string& error,
                const media::CancelFn& cancelled) override
  {
    return media::extractWaveform(path, streamIndex, buckets, peaks, error, cancelled);
  }
  bool saveJpeg(const media::Image& image, const std::string& path, int quality, std::string& error) override
  {
    return media::writeJpeg(image, path, quality, error);
  }
  bool loadImage(const std::string& path, media::Image& out, std::string& error) override
  {
    return media::readImage(path, out, error);
  }
};

} // namespace

#else

namespace {

// A build without the media library: the app runs, but says so for every video
// instead of showing empty pictures.
class SharedMedia final : public MediaAccess {
  static bool missing(std::string& error)
  {
    error = "This build of Shard cannot read videos";
    return false;
  }

public:
  bool probe(const std::string&, media::MediaInfo&, std::string& error) override { return missing(error); }
  bool frame(const std::string&, double, int, int, media::Image&, std::string& error) override { return missing(error); }
  bool frames(const std::string&, const std::vector<double>&, int, int, const std::function<void(size_t, media::Image&&)>&,
              std::string& error, const media::CancelFn&) override
  {
    return missing(error);
  }
  bool waveform(const std::string&, int, int, std::vector<float>&, std::string& error, const media::CancelFn&) override
  {
    return missing(error);
  }
  bool saveJpeg(const media::Image&, const std::string&, int, std::string& error) override { return missing(error); }
  bool loadImage(const std::string&, media::Image&, std::string& error) override { return missing(error); }
};

} // namespace

#endif

bool mediaAvailable()
{
#ifdef SHARD_HAS_MEDIA
  return true;
#else
  return false;
#endif
}

std::unique_ptr<MediaAccess> createMediaAccess()
{
  return std::make_unique<SharedMedia>();
}

} // namespace shard::ui::services
