// Small building blocks for the service layer's "never block the UI thread"
// rule: results, change notifications, and the executor that brings work back
// to the UI thread.
#pragma once

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace shard::ui::services {

using Task = std::function<void()>;

// Runs a task on the UI thread, later and in order. Must be callable from any
// thread and must never run the task inline: callers may hold a lock.
using Executor = std::function<void(Task)>;

struct Unit {};

// Success value or a message that can be shown to the user as it is.
template <class T> class Result {
public:
  static Result success(T value) { return Result(std::move(value), {}); }
  static Result failure(std::string error) { return Result(std::nullopt, std::move(error)); }

  bool ok() const { return value_.has_value(); }
  explicit operator bool() const { return ok(); }
  const T& value() const { return *value_; }
  T& value() { return *value_; }
  const T* operator->() const { return &*value_; }
  const std::string& error() const { return error_; }

private:
  Result(std::optional<T> value, std::string error) : value_(std::move(value)), error_(std::move(error)) {}
  std::optional<T> value_;
  std::string error_;
};

using Status = Result<Unit>;
inline Status okStatus() { return Status::success({}); }

// Called exactly once on the UI thread. An empty callback means the caller does
// not care; failures of such calls are still logged by the service.
template <class T> using Callback = std::function<void(Result<T>)>;
using StatusCallback = Callback<Unit>;

// Keeps a subscription alive; dropping it unsubscribes. Safe to destroy from
// inside a notification and after the signal itself is gone.
class [[nodiscard]] Subscription {
public:
  Subscription() = default;
  explicit Subscription(std::function<void()> cancel) : cancel_(std::move(cancel)) {}
  Subscription(Subscription&& other) noexcept : cancel_(std::exchange(other.cancel_, nullptr)) {}
  Subscription& operator=(Subscription&& other) noexcept
  {
    if (this != &other) {
      reset();
      cancel_ = std::exchange(other.cancel_, nullptr);
    }
    return *this;
  }
  ~Subscription() { reset(); }
  void reset()
  {
    if (auto cancel = std::exchange(cancel_, nullptr))
      cancel();
  }

private:
  std::function<void()> cancel_;
};

// Change notification. UI thread only: subscribe, emit and unsubscribe all
// happen there, so no locking is needed.
template <class... Args> class Signal {
public:
  using Handler = std::function<void(const Args&...)>;

  Subscription subscribe(Handler handler)
  {
    auto entry = std::make_shared<Entry>(Entry{std::move(handler), true});
    state_->entries.push_back(entry);
    return Subscription([weak = std::weak_ptr<State>(state_), entry] {
      entry->live = false;
      if (const auto state = weak.lock())
        std::erase(state->entries, entry);
    });
  }

  void emit(const Args&... args) const
  {
    // A copy, so handlers may subscribe, unsubscribe or destroy the signal.
    const auto entries = state_->entries;
    for (const auto& entry : entries)
      if (entry->live)
        entry->handler(args...);
  }

private:
  struct Entry {
    Handler handler;
    bool live;
  };
  struct State {
    std::vector<std::shared_ptr<Entry>> entries;
  };
  std::shared_ptr<State> state_ = std::make_shared<State>();
};

// Lets the caller give up on a long job (waveform, filmstrip, import). The
// job's callback then reports "Cancelled".
class CancelToken {
public:
  CancelToken() = default;
  explicit CancelToken(std::function<void()> cancel) : cancel_(std::move(cancel)) {}
  void cancel()
  {
    if (auto cancel = std::exchange(cancel_, nullptr))
      cancel();
  }

private:
  std::function<void()> cancel_;
};

inline constexpr const char* kCancelled = "Cancelled";

} // namespace shard::ui::services
