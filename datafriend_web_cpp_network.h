#pragma once
#include "datafriend_web_engine.h"
#include "datafriend_web_identity.h"
#include <chrono>
#include <exception>
namespace datafriend {
inline std::string datafriend_web_cpp_public_key_hex(const DatafriendWebCppIdentity &key) {
  constexpr char hex[] = "0123456789abcdef";
  std::string out;
  for (auto b : key.public_key()) {
    out += hex[b >> 4];
    out += hex[b & 15];
  }
  return out;
}
class DatafriendWebCppNetwork {
  struct DatafriendWebCppCallback {
    std::function<void(const std::vector<uint64_t> &)> fn;
    DatafriendWebCppNetwork *owner;
  };
  std::exception_ptr callback_error_;
  void *handle_;
  std::vector<std::unique_ptr<DatafriendWebCppCallback>> callbacks_;
  static void publish(void *p, const uint64_t *ids, size_t size) noexcept {
    // Never unwind through the C driver. Surface callback exceptions on pump().
    auto *c = static_cast<DatafriendWebCppCallback *>(p);
    try {
      if (c->fn)
        c->fn(std::vector<uint64_t>(ids, ids + size));
    } catch (...) {
      if (!c->owner->callback_error_)
        c->owner->callback_error_ = std::current_exception();
    }
  }

public:
  using DatafriendWebCppRequestTiming = DatafriendWebRequestTiming;
  struct DatafriendWebCppStatistics : DatafriendWebNetworkStats {
    std::vector<DatafriendWebCppRequestTiming> request_samples;
  };

private:
  mutable DatafriendWebCppStatistics stats_{};
  mutable std::string error_;

public:
  DatafriendWebCppNetwork(std::string address, uint16_t port) {
    detail::DatafriendWebCppBuffer b;
    handle_ = datafriend_web_network_open(address.c_str(), port, &b.value);
    if (!handle_)
      throw std::runtime_error(b.take());
  }
  ~DatafriendWebCppNetwork() { datafriend_web_network_close(handle_); }
  DatafriendWebCppNetwork(const DatafriendWebCppNetwork &) = delete;
  DatafriendWebCppNetwork &operator=(const DatafriendWebCppNetwork &) = delete;
  uint32_t push(DatafriendWebCppEngine &db, DatafriendWebCppIdentity &id) {
    detail::DatafriendWebCppBuffer b;
    auto c = datafriend_web_network_push(handle_, db.native_handle(), id.native_handle(), &b.value);
    if (!c)
      throw std::runtime_error(b.take());
    return c;
  }
  uint32_t subscribe(DatafriendWebCppEngine &db, std::string key,
                     std::function<void(const std::vector<uint64_t> &)> f = {}) {
    auto cb = std::make_unique<DatafriendWebCppCallback>();
    cb->fn = std::move(f);
    cb->owner = this;
    callbacks_.reserve(callbacks_.size() + 1);
    detail::DatafriendWebCppBuffer b;
    auto id =
        datafriend_web_network_subscribe(handle_, db.native_handle(), key.c_str(), publish, cb.get(), &b.value);
    if (!id)
      throw std::runtime_error(b.take());
    callbacks_.push_back(std::move(cb));
    return id;
  }
  void pump(std::chrono::microseconds budget = std::chrono::microseconds(1500)) {
    if (budget.count() < 0)
      throw std::invalid_argument("negative pump budget");
    datafriend_web_network_pump(handle_, uint64_t(budget.count()));
    if (callback_error_)
      std::rethrow_exception(std::exchange(callback_error_, {}));
  }
  void measure_requests(std::chrono::milliseconds interval = {}) {
    if (interval.count() < 0)
      throw std::invalid_argument("negative heartbeat interval");
    detail::DatafriendWebCppBuffer b;
    detail::datafriend_web_cpp_check(datafriend_web_network_measure(handle_, uint64_t(interval.count()), &b.value), b);
  }
  void online(bool enabled) { datafriend_web_network_online(handle_, enabled); }
  bool connected() const { return datafriend_web_network_connected(handle_); }
  bool settled() const { return datafriend_web_network_settled(handle_); }
  const std::string &error() const {
    error_ = datafriend_web_network_error(handle_);
    return error_;
  }
  const DatafriendWebCppStatistics &stats() const {
    static_cast<DatafriendWebNetworkStats &>(stats_) = *datafriend_web_network_statistics(handle_);
    size_t n;
    auto *samples = datafriend_web_network_samples(handle_, &n);
    if (n)
      stats_.request_samples.assign(samples, samples + n);
    else
      stats_.request_samples.clear();
    return stats_;
  }
};
} // namespace datafriend
