// A small file can ask for a lot: variables that use each other ten times over,
// lists of selectors inside of lists. Counts the work a theme causes, roughly in
// characters that are looked at or written, and ends it when it gets too much.
// Counting gives the same result on every PC, which a clock would not.
#pragma once

#include <cstddef>
#include <stdexcept>

namespace shard::ui::themes::css {

// Not Unsupported: that costs a theme one line, this ends the translation.
struct TooMuchWork : std::runtime_error {
  TooMuchWork() : std::runtime_error("This takes too long to work out.") {}
};

class Work {
public:
  // The style sheet of the whole old app, 120 KB, needs 4 million. The slowest
  // sheets found so far take half a second for all of it.
  static constexpr size_t kTheme = 50'000'000;

  explicit Work(size_t most = kTheme) : left_(most) {}

  void spend(size_t amount)
  {
    if (amount > left_) {
      left_ = 0;
      throw TooMuchWork();
    }
    left_ -= amount;
  }
  size_t left() const { return left_; }

private:
  size_t left_;
};

} // namespace shard::ui::themes::css
