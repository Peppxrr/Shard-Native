// Linux uses Velopack's own HTTP client. It reports progress in larger steps
// than the Windows transport and reads every package from the latest release,
// so it downloads the whole package unless the latest release holds all
// changes since the installed version.
#include "../../update_source.h"

#include <sys/statfs.h>

#include <stdexcept>

namespace shard::update {

namespace {

class VelopackSource final : public UpdateSource {
public:
  explicit VelopackSource(const UpdateFeed& feed)
  {
    if (!feed.folder.empty()) {
      source_ = vpkc_new_source_file(feed.folder.c_str());
    } else {
      // The limit covers a complete package on a slow line. Without one, a
      // connection that stops answering would never end.
      vpkc_http_options_t options{};
      options.TimeoutMilliseconds = 60 * 60 * 1000;
      source_ = vpkc_new_source_http_url_with_options(feed.feedBase.c_str(), &options);
    }
    if (!source_)
      throw std::runtime_error("Could not open the update source");
  }
  ~VelopackSource() override { vpkc_free_source(source_); }
  VelopackSource(const VelopackSource&) = delete;
  VelopackSource& operator=(const VelopackSource&) = delete;

  vpkc_update_source_t* handle() override { return source_; }

private:
  vpkc_update_source_t* source_ = nullptr;
};

} // namespace

std::unique_ptr<UpdateSource> createUpdateSource(const UpdateFeed& feed, const std::string&, SourceEvents)
{
  return std::make_unique<VelopackSource>(feed);
}

bool onNetwork(const std::filesystem::path& folder)
{
  struct statfs info {};
  if (statfs(folder.c_str(), &info) != 0)
    return false; // does not exist, which is refused as well
  switch (static_cast<unsigned long>(info.f_type) & 0xFFFFFFFFul) {
  case 0x6969ul:     // NFS
  case 0xFF534D42ul: // CIFS
  case 0xFE534D42ul: // SMB2
  case 0x517Bul:     // SMB
    return true;
  default:
    return false;
  }
}

} // namespace shard::update
