// FIFO of encoded packets in fixed chunks. Appending never moves old packets,
// and a snapshot shares whole chunks instead of touching every packet's
// reference count, so both stay short under the ring's mutex even with ten
// minutes of six audio tracks buffered.
//
// The queue itself is not synchronized. A View stays valid and constant while
// the queue keeps changing on other threads, provided it was taken under the
// same lock that guards push() and popFront().
#pragma once

#include "media/packet.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <utility>
#include <vector>

namespace shard {

class PacketQueue {
  static constexpr size_t kChunk = 64;
  using Chunk = std::array<EncodedPacket, kChunk>;

public:
  // Packets [begin, end), addressed by their position in the stream.
  class View {
  public:
    uint64_t begin() const { return begin_; }
    uint64_t end() const { return end_; }
    bool empty() const { return begin_ == end_; }
    const EncodedPacket& at(uint64_t position) const
    {
      const uint64_t offset = position - base_;
      return (*chunks_[static_cast<size_t>(offset / kChunk)])[static_cast<size_t>(offset % kChunk)];
    }
    // Keep only [begin, end) and release chunks outside it.
    void narrow(uint64_t begin, uint64_t end)
    {
      begin_ = std::clamp(begin, begin_, end_);
      end_ = std::clamp(end, begin_, end_);
      const auto first = static_cast<size_t>((begin_ - base_) / kChunk);
      const auto last = static_cast<size_t>((end_ - base_ + kChunk - 1) / kChunk);
      chunks_.resize(std::min(last, chunks_.size()));
      chunks_.erase(chunks_.begin(), chunks_.begin() + static_cast<std::ptrdiff_t>(std::min(first, chunks_.size())));
      base_ += first * kChunk;
    }

  private:
    friend class PacketQueue;
    std::vector<std::shared_ptr<const Chunk>> chunks_;
    uint64_t base_ = 0;
    uint64_t begin_ = 0;
    uint64_t end_ = 0;
  };

  bool empty() const { return begin_ == end_; }
  uint64_t begin() const { return begin_; }
  uint64_t end() const { return end_; }
  const EncodedPacket& front() const { return at(begin_); }
  const EncodedPacket& back() const { return at(end_ - 1); }
  const EncodedPacket& at(uint64_t position) const
  {
    const uint64_t offset = position - base_;
    return (*chunks_[static_cast<size_t>(offset / kChunk)])[static_cast<size_t>(offset % kChunk)];
  }

  void push(const EncodedPacket& packet)
  {
    const uint64_t offset = end_ - base_;
    if (offset == chunks_.size() * kChunk)
      chunks_.push_back(std::make_shared<Chunk>());
    (*chunks_[static_cast<size_t>(offset / kChunk)])[static_cast<size_t>(offset % kChunk)] = packet;
    ++end_;
  }

  void popFront()
  {
    // Free the payload now rather than with its chunk, unless a snapshot still
    // reads it. Views are only created under the caller's lock, so a count of
    // one cannot grow meanwhile; the fence orders this write after the last
    // read of a view that was just released on another thread.
    auto& chunk = chunks_.front();
    const auto slot = static_cast<size_t>(begin_ - base_);
    if (chunk.use_count() == 1) {
      std::atomic_thread_fence(std::memory_order_acquire);
      (*chunk)[slot].buffer = {};
    }
    ++begin_;
    if (begin_ - base_ == kChunk) {
      chunks_.pop_front();
      base_ += kChunk;
    }
  }

  View view() const
  {
    View out;
    out.chunks_.assign(chunks_.begin(), chunks_.end());
    out.base_ = base_;
    out.begin_ = begin_;
    out.end_ = end_;
    return out;
  }

private:
  std::deque<std::shared_ptr<Chunk>> chunks_;
  uint64_t base_ = 0; // position of chunks_.front()[0]
  uint64_t begin_ = 0;
  uint64_t end_ = 0;
};

} // namespace shard
