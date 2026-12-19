#pragma once

// The transport behind Velopack's update manager, one implementation per
// platform.

#include "update_feed.h"

#include "Velopack.h"

#include <functional>
#include <memory>
#include <string>

namespace shard::update {

struct SourceEvents {
  // A package download starts. Called on the thread that downloads.
  std::function<void(const vpkc_asset_t&)> started;
  // Bytes of that package received so far.
  std::function<void(uint64_t)> received;
  // Why a request failed. The library only reports that it did.
  std::function<void(const std::string&)> failed;
};

class UpdateSource {
public:
  virtual ~UpdateSource() = default;
  // Must not be used after this object is gone.
  virtual vpkc_update_source_t* handle() = 0;
  // The server answered that there is no feed file, as opposed to not
  // answering at all.
  virtual bool feedMissing() const { return false; }
  virtual void cancel() {}
};

std::unique_ptr<UpdateSource> createUpdateSource(const UpdateFeed& feed, const std::string& userAgent,
                                                 SourceEvents events);

} // namespace shard::update
