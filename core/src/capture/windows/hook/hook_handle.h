// RAII for the Win32 handles and mappings the hook client holds.
#pragma once

#include <windows.h>

#include <utility>

namespace shard::hook {

class UniqueHandle {
public:
  UniqueHandle() = default;
  explicit UniqueHandle(HANDLE handle) : handle_(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
  UniqueHandle(UniqueHandle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
  UniqueHandle& operator=(UniqueHandle&& other) noexcept
  {
    if (this != &other) {
      reset();
      handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
  }
  ~UniqueHandle() { reset(); }

  void reset()
  {
    if (handle_)
      CloseHandle(std::exchange(handle_, nullptr));
  }
  HANDLE get() const { return handle_; }
  explicit operator bool() const { return handle_ != nullptr; }

private:
  HANDLE handle_ = nullptr;
};

// A read/write view of a whole file mapping.
class MappedView {
public:
  MappedView() = default;
  explicit MappedView(HANDLE mapping) : data_(MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0))
  {
    MEMORY_BASIC_INFORMATION info = {};
    // The other process made the section. Pages it only reserved fault when
    // they are read.
    if (data_ && VirtualQuery(data_, &info, sizeof(info)) && info.State == MEM_COMMIT)
      size_ = info.RegionSize;
  }
  MappedView(MappedView&& other) noexcept
      : data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0))
  {
  }
  MappedView& operator=(MappedView&& other) noexcept
  {
    if (this != &other) {
      reset();
      data_ = std::exchange(other.data_, nullptr);
      size_ = std::exchange(other.size_, 0);
    }
    return *this;
  }
  ~MappedView() { reset(); }

  void reset()
  {
    if (data_)
      UnmapViewOfFile(std::exchange(data_, nullptr));
    size_ = 0;
  }
  void* data() const { return data_; }
  // Bytes that can be accessed (the mapping's size rounded up to pages, 0 when
  // the memory is not committed).
  size_t size() const { return size_; }
  explicit operator bool() const { return data_ != nullptr; }

private:
  void* data_ = nullptr;
  size_t size_ = 0;
};

// True when the object is signalled now; never waits. An abandoned mutex (its
// owner died) counts: the caller owns it and must release it.
inline bool signalled(HANDLE handle)
{
  if (!handle)
    return false;
  const DWORD result = WaitForSingleObject(handle, 0);
  return result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
}

} // namespace shard::hook
