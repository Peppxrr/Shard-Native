#include "../../update_source.h"
#include "http_client.h"

#include <windows.h>

#include <cstring>
#include <filesystem>
#include <new>

namespace shard::update {

namespace {

constexpr size_t kMaxFeed = 8 * 1024 * 1024;

std::filesystem::path fromUtf8(const char* text)
{
  const std::string value(text);
  return std::filesystem::path(std::u8string(value.begin(), value.end()));
}

class FolderSource final : public UpdateSource {
public:
  explicit FolderSource(const std::filesystem::path& folder)
      : source_(vpkc_new_source_file(reinterpret_cast<const char*>(folder.u8string().c_str())))
  {
    if (!source_)
      throw std::runtime_error("Could not open the update folder");
  }
  ~FolderSource() override { vpkc_free_source(source_); }
  FolderSource(const FolderSource&) = delete;
  FolderSource& operator=(const FolderSource&) = delete;
  vpkc_update_source_t* handle() override { return source_; }

private:
  vpkc_update_source_t* source_;
};

// The callbacks run on the thread that called the update manager and must not
// let an exception reach the library, which is written in another language.
class HttpSource final : public UpdateSource {
public:
  HttpSource(const UpdateFeed& feed, const std::string& userAgent, SourceEvents events)
      : feed_(feed), events_(std::move(events)), client_(userAgent)
  {
    source_ = vpkc_new_source_custom_callback(&HttpSource::onFeed, &HttpSource::onFreeFeed, &HttpSource::onDownload, this);
    if (!source_)
      throw std::runtime_error("Could not open the update source");
  }
  ~HttpSource() override { vpkc_free_source(source_); }
  HttpSource(const HttpSource&) = delete;
  HttpSource& operator=(const HttpSource&) = delete;

  vpkc_update_source_t* handle() override { return source_; }
  bool feedMissing() const override { return feedMissing_; }
  void cancel() override { client_.cancel(); }

private:
  static char* onFeed(void* self, const char* name)
  {
    auto& source = *static_cast<HttpSource*>(self);
    source.feedMissing_ = false;
    try {
      const std::string body = source.client_.get(source.feed_.feedBase + name, kMaxFeed);
      char* copy = new (std::nothrow) char[body.size() + 1];
      if (copy)
        std::memcpy(copy, body.c_str(), body.size() + 1);
      return copy;
    } catch (const HttpError& error) {
      source.feedMissing_ = error.status() == 404;
      source.log(error.what());
    } catch (const std::exception& error) {
      source.log(error.what());
    }
    return nullptr;
  }

  static void onFreeFeed(void*, char* text) { delete[] text; }

  static bool onDownload(void* self, const vpkc_asset_t* asset, const char* path, size_t)
  {
    auto& source = *static_cast<HttpSource*>(self);
    try {
      if (source.events_.started)
        source.events_.started(*asset);
      source.client_.download(packageUrl(source.feed_, asset->Version, asset->FileName), fromUtf8(path), asset->Size,
                              source.events_.received);
      return true;
    } catch (const std::exception& error) {
      source.log(error.what());
      return false;
    }
  }

  void log(const char* message) const
  {
    if (events_.failed)
      events_.failed(message);
  }

  UpdateFeed feed_;
  SourceEvents events_;
  HttpClient client_;
  bool feedMissing_ = false;
  vpkc_update_source_t* source_ = nullptr;
};

} // namespace

std::unique_ptr<UpdateSource> createUpdateSource(const UpdateFeed& feed, const std::string& userAgent,
                                                 SourceEvents events)
{
  if (!feed.folder.empty())
    return std::make_unique<FolderSource>(feed.folder);
  return std::make_unique<HttpSource>(feed, userAgent, std::move(events));
}

bool onNetwork(const std::filesystem::path& folder)
{
  const auto remote = [](const std::filesystem::path& path) {
    const std::wstring root = path.root_path().wstring();
    return root.starts_with(L"\\\\") || GetDriveTypeW(root.c_str()) == DRIVE_REMOTE;
  };
  if (remote(folder))
    return true;
  std::error_code error;
  const std::filesystem::path real = std::filesystem::canonical(folder, error); // follows links
  return !error && remote(real);
}

} // namespace shard::update
