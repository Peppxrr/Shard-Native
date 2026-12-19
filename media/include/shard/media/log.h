// Where the media library's diagnostics go. Library code never writes to
// stderr itself; the host routes lines into its own asynchronous log.
#pragma once

#include <functional>
#include <string>

namespace shard::media {

// Lines without a trailing newline, from any media thread. The sink must not
// block. Without one, diagnostics are dropped.
void setLogSink(std::function<void(const std::string&)> sink);

} // namespace shard::media
