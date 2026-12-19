// What the keyboard hook does with one event. Apart from the hook, so that the
// rules can be tested without one.
#pragma once

#include "platform/keyboard_hook.h"

#include <array>
#include <atomic>

namespace shard::ui::platform {

class KeyFilter {
public:
  struct Verdict {
    bool report = false;
    bool swallow = false;
    KeyPress press;
  };

  // Any thread.
  void watch(const std::vector<uint32_t>& keys)
  {
    std::array<uint64_t, 4> bits{};
    for (const uint32_t vk : keys)
      if (vk < 256)
        bits[vk / 64] |= uint64_t{1} << (vk % 64);
    for (size_t i = 0; i < bits.size(); ++i)
      watched_[i].store(bits[i], std::memory_order_relaxed);
  }
  void setExclusive(bool exclusive) { exclusive_.store(exclusive, std::memory_order_relaxed); }

  // Hook thread. `isDown(vk)` is the system's key state before this event;
  // `ours` tells whether one of our windows has the focus, and is only asked
  // when it matters.
  template <class IsDown, class Ours> Verdict handle(uint32_t vk, bool down, IsDown&& isDown, Ours&& ours)
  {
    Verdict verdict;
    if (vk == 0 || vk >= 256)
      return verdict;
    const bool wasSwallowed = swallowed_[vk];
    const bool exclusive = exclusive_.load(std::memory_order_relaxed) && ours();
    if (down) {
      // A swallowed press never reaches the system's key state, so those are
      // remembered here.
      const auto held = [&](uint32_t key) { return swallowed_[key] || isDown(key); };
      verdict.press = {vk,
                       held(0x11) || held(0xa2) || held(0xa3),
                       held(0x12) || held(0xa4) || held(0xa5),
                       held(0x10) || held(0xa0) || held(0xa1),
                       held(0x5b) || held(0x5c),
                       true,
                       held(vk)};
      verdict.swallow = exclusive || (wasSwallowed && held(vk)); // the rest of a held key stays away, too
      swallowed_[vk] = verdict.swallow;
      verdict.report =
          exclusive || (!verdict.swallow && (watched_[vk / 64].load(std::memory_order_relaxed) >> (vk % 64) & 1));
    } else {
      // A release follows its press, or other programs would see a key that is
      // stuck or one that was never pressed.
      verdict.swallow = wasSwallowed;
      swallowed_[vk] = false;
      verdict.report = exclusive;
      verdict.press.vk = vk;
      verdict.press.down = false;
      const auto held = [&](uint32_t key) { return key != vk && (swallowed_[key] || isDown(key)); };
      verdict.press.ctrl = held(0xa2) || held(0xa3);
      verdict.press.alt = held(0xa4) || held(0xa5);
      verdict.press.shift = held(0xa0) || held(0xa1);
      verdict.press.meta = held(0x5b) || held(0x5c);
    }
    return verdict;
  }

private:
  std::array<std::atomic<uint64_t>, 4> watched_{};
  std::atomic<bool> exclusive_{false};
  std::array<bool, 256> swallowed_{};
};

} // namespace shard::ui::platform
