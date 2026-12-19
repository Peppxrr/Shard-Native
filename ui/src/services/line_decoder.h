// Splits a child's output into lines. Pipe reads cut the stream anywhere, also
// inside a UTF-8 character or between CR and LF.
#pragma once

#include "services/text.h"

#include <functional>
#include <string>
#include <string_view>

namespace shard::ui::services {

class LineDecoder {
public:
  explicit LineDecoder(std::function<void(std::string)> line) : line_(std::move(line)) {}

  void push(std::string_view chunk)
  {
    pending_.append(chunk);
    size_t start = 0;
    for (size_t end; (end = pending_.find('\n', start)) != std::string::npos; start = end + 1)
      deliver(std::string_view(pending_).substr(start, end - start));
    pending_.erase(0, start);
  }

  // The stream ended: the rest is a line even without a newline, because the
  // last words of a crashing process matter most.
  void finish()
  {
    if (!pending_.empty())
      deliver(pending_);
    pending_.clear();
  }

private:
  void deliver(std::string_view text)
  {
    if (!text.empty() && text.back() == '\r')
      text.remove_suffix(1);
    line_(sanitizeUtf8(text));
  }

  std::function<void(std::string)> line_;
  std::string pending_;
};

} // namespace shard::ui::services
