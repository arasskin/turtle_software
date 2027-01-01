#pragma once
// Compatibility adapter for existing C++ callers/tests; worker is C99.
#include "datafriend_web_flush.h"
#include <chrono>
#include <functional>
#include <system_error>
#include <thread>
namespace datafriend {
class DatafriendWebCppAsyncFlush {
  std::function<int()> sync_;
  mutable DatafriendWebFlush state_{};
  static int sync(void *p) noexcept {
    try {
      return static_cast<DatafriendWebCppAsyncFlush *>(p)->sync_();
    } catch (...) {
      return EIO;
    }
  }
  static void check(int rc) {
    if (rc)
      throw std::system_error(rc, std::generic_category(), "Datafriend disk flush failed");
  }

public:
  explicit DatafriendWebCppAsyncFlush(std::function<int()> f,
                       std::chrono::milliseconds interval = std::chrono::milliseconds(100))
      : sync_(std::move(f)) {
    if (interval.count() < 0)
      throw std::invalid_argument("negative flush interval");
    check(datafriend_web_flush_init(&state_, sync, this, uint64_t(interval.count())));
  }
  ~DatafriendWebCppAsyncFlush() { datafriend_web_flush_destroy(&state_); }
  DatafriendWebCppAsyncFlush(const DatafriendWebCppAsyncFlush &) = delete;
  DatafriendWebCppAsyncFlush &operator=(const DatafriendWebCppAsyncFlush &) = delete;
  void written() { datafriend_web_flush_written(&state_); }
  void check() const { check(datafriend_web_flush_check(&state_)); }
  void flush() { check(datafriend_web_flush_barrier(&state_)); }
  int stop() noexcept { return datafriend_web_flush_stop(&state_); }
  uint64_t attempts() const { return datafriend_web_flush_attempts(&state_); }
};
} // namespace datafriend
