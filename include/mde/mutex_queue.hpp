#pragma once
#include <deque>
#include <mutex>

namespace mde {

// Baseline queue (std::mutex + std::deque) used only to benchmark the
// lock-free SpscRing against the "obvious" thread-safe queue.
template <typename T>
class MutexQueue {
 public:
  bool try_push(const T& v) {
    std::lock_guard<std::mutex> lk(m_);
    q_.push_back(v);
    return true;
  }
  bool try_pop(T& out) {
    std::lock_guard<std::mutex> lk(m_);
    if (q_.empty()) return false;
    out = q_.front();
    q_.pop_front();
    return true;
  }

 private:
  std::mutex m_;
  std::deque<T> q_;
};

}  // namespace mde
