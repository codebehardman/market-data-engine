#pragma once
#include <atomic>
#include <cstddef>
#include <type_traits>
#include <vector>

namespace mde {

// Cache-line size used to keep producer and consumer indices apart.
// Apple Silicon uses 128-byte lines; x86 and most ARM servers use 64.
#if defined(__APPLE__) && defined(__aarch64__)
inline constexpr std::size_t kCacheLine = 128;
#else
inline constexpr std::size_t kCacheLine = 64;
#endif

// Single-producer / single-consumer lock-free ring buffer.
//
// - Capacity is rounded up to a power of two so indices wrap with a mask.
// - head_ (consumer) and tail_ (producer) live on separate cache lines to
//   avoid false sharing between the two threads.
// - Each side keeps a cached copy of the other side's index and only reloads
//   the shared atomic when the cached value says the ring is full/empty.
//   This cuts cross-core cache traffic on the hot path.
// - Publication uses release stores and acquire loads; no locks, no CAS.
template <typename T>
class SpscRing {
  static_assert(std::is_trivially_copyable_v<T>, "SpscRing stores trivially copyable types");

 public:
  explicit SpscRing(std::size_t capacity) {
    std::size_t cap = 2;
    while (cap < capacity) cap <<= 1;
    buf_.resize(cap);
    mask_ = cap - 1;
  }

  SpscRing(const SpscRing&) = delete;
  SpscRing& operator=(const SpscRing&) = delete;

  // Producer only. Returns false if the ring is full.
  bool try_push(const T& v) noexcept {
    const std::size_t tail = tail_.load(std::memory_order_relaxed);
    if (tail - head_cache_ > mask_) {  // looks full: refresh the consumer index
      head_cache_ = head_.load(std::memory_order_acquire);
      if (tail - head_cache_ > mask_) return false;
    }
    buf_[tail & mask_] = v;
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  // Consumer only. Returns false if the ring is empty.
  bool try_pop(T& out) noexcept {
    const std::size_t head = head_.load(std::memory_order_relaxed);
    if (head == tail_cache_) {  // looks empty: refresh the producer index
      tail_cache_ = tail_.load(std::memory_order_acquire);
      if (head == tail_cache_) return false;
    }
    out = buf_[head & mask_];
    head_.store(head + 1, std::memory_order_release);
    return true;
  }

  std::size_t capacity() const noexcept { return mask_ + 1; }

  // Approximate (racy) size, for monitoring only.
  std::size_t size_approx() const noexcept {
    return tail_.load(std::memory_order_acquire) - head_.load(std::memory_order_acquire);
  }

 private:
  std::vector<T> buf_;
  std::size_t mask_ = 0;

  alignas(kCacheLine) std::atomic<std::size_t> head_{0};  // written by consumer
  alignas(kCacheLine) std::size_t tail_cache_ = 0;        // consumer's view of tail
  alignas(kCacheLine) std::atomic<std::size_t> tail_{0};  // written by producer
  alignas(kCacheLine) std::size_t head_cache_ = 0;        // producer's view of head
};

// Spin-wait hint: cheap pause instruction on x86/ARM while busy-polling.
inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  asm volatile("yield");
#endif
}

}  // namespace mde
