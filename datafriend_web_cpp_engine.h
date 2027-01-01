#pragma once
// Optional ownership/exception adapter. Persistence, indexes, evaluation,
// publication and reconciliation live entirely in the C99 library.
#include "datafriend_web_attributes.h"
#include "datafriend_web_wire_codec.h"
#include <ankerl/unordered_dense.h>
#include <algorithm>
#include <memory>
#include <optional>
#include <vector>
#include <string>
#include <stdexcept>
#include <map>
#include <functional>
#include <utility>
#include <cstring>
namespace datafriend {
using DatafriendWebCppBytes = std::string;
namespace detail {
struct DatafriendWebCppBuffer {
  DatafriendWebBuffer value{};
  ~DatafriendWebCppBuffer() { datafriend_web_free(value.data); }
  std::string_view view() const {
    return {value.data ? reinterpret_cast<const char *>(value.data) : "", value.size};
  }
  DatafriendWebCppBytes take() const { return DatafriendWebCppBytes(view()); }
};
inline void datafriend_web_cpp_check(int rc, const DatafriendWebCppBuffer &b) {
  if (rc)
    throw std::runtime_error(b.take());
}
inline std::vector<uint64_t> datafriend_web_cpp_changes(std::string_view b) {
  DatafriendWebProtocolCppReader r{b};
  auto n = r.count(8);
  std::vector<uint64_t> ids;
  ids.reserve(n);
  while (n--)
    ids.push_back(r.u64());
  r.end();
  return ids;
}
inline void datafriend_web_cpp_valid_entity(uint64_t id) {
  if (id > UINT32_MAX)
    throw std::invalid_argument("entity ID exceeds namespace uint32 range");
}
} // namespace detail
struct DatafriendWebCppTriple {
  uint64_t entity;
  std::string attribute;
  DatafriendWebCppBytes value;
  bool operator==(const DatafriendWebCppTriple &) const = default;
};
struct DatafriendWebCppBoxedValue {
  void *handle;
  std::string_view value;
  uint64_t hash;
  explicit DatafriendWebCppBoxedValue(void *p) : handle(p) {
    const uint8_t *b;
    size_t n;
    datafriend_web_box_value(p, &b, &n, &hash);
    value = {reinterpret_cast<const char *>(b), n};
    datafriend_web_box_keep(p);
  }
  ~DatafriendWebCppBoxedValue() { datafriend_web_box_drop(handle); }
  DatafriendWebCppBoxedValue(const DatafriendWebCppBoxedValue &) = delete;
};
using DatafriendWebCppValueRef = std::shared_ptr<const DatafriendWebCppBoxedValue>;
struct DatafriendWebCppValueHash {
  size_t operator()(const DatafriendWebCppValueRef &v) const noexcept { return v->hash; }
};
struct DatafriendWebCppValueEqual {
  bool operator()(const DatafriendWebCppValueRef &a, const DatafriendWebCppValueRef &b) const noexcept {
    return a == b || a->value == b->value;
  }
};
class DatafriendWebCppViewScope {
  struct DatafriendWebCppBoxes {
    ankerl::unordered_dense::map<void *, std::weak_ptr<const DatafriendWebCppBoxedValue>> values;
  };
  std::shared_ptr<DatafriendWebCppBoxes> boxes_ = std::make_shared<DatafriendWebCppBoxes>();

public:
  const std::string name;
  explicit DatafriendWebCppViewScope(std::string n = "default") : name(std::move(n)) {}
  std::optional<uint32_t> find(std::string_view name) const {
    for (auto a : attribute_definitions)
      if (a.name == name)
        return a.id;
    return {};
  }
  std::string name_of(uint32_t id) const {
    for (auto a : attribute_definitions)
      if (a.id == id)
        return std::string(a.name);
    throw std::out_of_range("unknown shared attribute");
  }
  uint64_t next_id() const {
    uint64_t n = 1;
    for (auto a : attribute_definitions)
      n = std::max(n, uint64_t(a.id) + 1);
    return n;
  }
  uint32_t intern(std::string name) {
    auto id = find(name);
    if (!id)
      throw std::invalid_argument("unknown shared attribute");
    return *id;
  }
  DatafriendWebCppValueRef box(void *p) const {
    auto it = boxes_->values.find(p);
    if (it != boxes_->values.end())
      if (auto v = it->second.lock())
        return v;
    std::weak_ptr<DatafriendWebCppBoxes> cache = boxes_;
    DatafriendWebCppValueRef v(new DatafriendWebCppBoxedValue(p), [cache, p](const DatafriendWebCppBoxedValue *b) {
      if (auto c = cache.lock())
        c->values.erase(p);
      delete b;
    });
    boxes_->values[p] = v;
    return v;
  }
};
inline uint64_t datafriend_web_cpp_pair_key(uint32_t e, uint32_t a) noexcept {
  return uint64_t(e) << 32 | a;
}
inline uint64_t datafriend_web_cpp_triple_hash(uint64_t key, const DatafriendWebCppBoxedValue &value) {
  DatafriendWebProtocolCppWriter w;
  w.u64(key);
  w.u64(value.hash);
  return datafriend_web_hash_bytes(w.data.data(), w.data.size());
}
class DatafriendWebCppQueryResult {
  std::shared_ptr<void> handle_;
  std::shared_ptr<DatafriendWebCppViewScope> scope_;
  mutable std::string_view borrowed_;
  void check() const {
    if (!datafriend_web_view_valid(handle_.get()))
      throw std::runtime_error("Datafriend recovery failed; reopen store");
  }

public:
  struct DatafriendWebCppEntry {
    uint64_t key;
    DatafriendWebCppValueRef value;
  };
  struct DatafriendWebCppChangeSummary {
    ankerl::unordered_dense::set<uint32_t> entities, attributes;
    bool membership = false, reset = true;
    void clear() {
      entities.clear();
      attributes.clear();
      membership = reset = false;
    }
  };

private:
  mutable DatafriendWebCppChangeSummary changes_;

public:
  explicit DatafriendWebCppQueryResult(std::shared_ptr<DatafriendWebCppViewScope> scope = std::make_shared<DatafriendWebCppViewScope>())
      : scope_(std::move(scope)) {
    auto *p =
        datafriend_web_view_empty(reinterpret_cast<const uint8_t *>(scope_->name.data()), scope_->name.size());
    if (!p)
      throw std::bad_alloc();
    handle_ = {p, datafriend_web_result_release};
  }
  DatafriendWebCppQueryResult(void *owned, std::shared_ptr<DatafriendWebCppViewScope> scope)
      : handle_(owned, datafriend_web_result_release), scope_(std::move(scope)) {}
  void *native_handle() const { return handle_.get(); }
  auto scope() const { return scope_; }
  bool shares_with(const DatafriendWebCppQueryResult &o) const {
    return datafriend_web_result_same(native_handle(), o.native_handle());
  }
  uint64_t size() const {
    check();
    return datafriend_web_view_size(native_handle());
  }
  bool empty() const { return size() == 0; }
  const DatafriendWebCppChangeSummary &changes() const {
    detail::DatafriendWebCppBuffer b;
    detail::datafriend_web_cpp_check(datafriend_web_result_changes(native_handle(), &b.value), b);
    DatafriendWebProtocolCppReader r{b.view()};
    changes_.clear();
    changes_.reset = r.u8();
    changes_.membership = r.u8();
    auto n = r.count(4);
    while (n--)
      changes_.entities.insert(r.u32());
    n = r.count(4);
    while (n--)
      changes_.attributes.insert(scope_->intern(r.blob()));
    r.end();
    return changes_;
  }
  std::optional<DatafriendWebCppEntry> get(uint64_t key) const {
    check();
    auto *v = datafriend_web_view_box(native_handle(), key);
    if (!v)
      return {};
    return DatafriendWebCppEntry{key, scope_->box(v)};
  }
  auto lookup(uint32_t entity, std::string_view attribute) const {
    auto a = scope_->find(attribute);
    return a ? get(datafriend_web_cpp_pair_key(entity, *a)) : std::optional<DatafriendWebCppEntry>{};
  }
  DatafriendWebCppTriple decode(const DatafriendWebCppEntry &e) const {
    return {e.key >> 32, scope_->name_of(uint32_t(e.key)), DatafriendWebCppBytes(e.value->value)};
  }
  template <class F> void for_each(F &&f) const {
    check();
    auto n = size();
    for (size_t i = 0; i < n; ++i) {
      uint64_t key;
      void *v = datafriend_web_view_at(native_handle(), i, &key);
      f(DatafriendWebCppEntry{key, scope_->box(v)});
    }
  }
  // No copy of value bytes. Consume the descriptor before another value() call;
  // its bytes remain borrowed until the next edit or release of the result.
  const std::string_view *value(uint32_t e, uint32_t a) const {
    DatafriendWebBuffer b{};
    int rc = datafriend_web_result_value(native_handle(), e, a, &b);
    if (rc < 0)
      throw std::runtime_error("invalid result");
    if (rc)
      return nullptr;
    borrowed_ = {reinterpret_cast<const char *>(b.data), b.size};
    return &borrowed_;
  }
  std::vector<uint32_t> entities(uint32_t order = 0, uint32_t secondary = 0) const {
    detail::DatafriendWebCppBuffer b;
    detail::datafriend_web_cpp_check(datafriend_web_result_entities(native_handle(), order, secondary, &b.value), b);
    std::vector<uint32_t> ids(b.value.size / 4);
    if (!ids.empty())
      std::memcpy(ids.data(), b.value.data, b.value.size);
    return ids;
  }
  std::vector<std::string> attribute_names(uint32_t entity) const {
    detail::DatafriendWebCppBuffer b;
    detail::datafriend_web_cpp_check(datafriend_web_result_attributes(native_handle(), entity, &b.value), b);
    DatafriendWebProtocolCppReader r{b.view()};
    auto n = r.count(4);
    std::vector<std::string> names;
    while (n--)
      names.push_back(r.blob());
    r.end();
    return names;
  }
  std::optional<uint32_t> find_entity(uint32_t a, std::string_view v) const {
    auto id =
        datafriend_web_result_find(native_handle(), a, reinterpret_cast<const uint8_t *>(v.data()), v.size());
    if (id == -2)
      throw std::runtime_error("invalid result");
    return id < 0 ? std::optional<uint32_t>{} : uint32_t(id);
  }
  uint64_t count_value(uint32_t a, std::string_view v) const {
    auto n = datafriend_web_result_count_value(native_handle(), a, reinterpret_cast<const uint8_t *>(v.data()),
                                   v.size());
    if (n < 0)
      throw std::runtime_error("invalid result");
    return uint64_t(n);
  }
  DatafriendWebCppBytes encode() const {
    detail::DatafriendWebCppBuffer b;
    detail::datafriend_web_cpp_check(datafriend_web_result_list(native_handle(), &b.value), b);
    return b.take();
  }
};
using DatafriendWebCppEntityRecord = std::map<std::string, DatafriendWebCppBytes>;
struct DatafriendWebCppTerm {
  int32_t variable = -1;
  DatafriendWebCppBytes constant;
};
struct DatafriendWebCppClause {
  DatafriendWebCppTerm entity;
  std::string attribute;
  DatafriendWebCppTerm value;
};
struct DatafriendWebCppQuery {
  std::vector<DatafriendWebCppClause> clauses;
  std::vector<uint32_t> projection;
  bool all = false;
};
struct DatafriendWebCppEdit {
  std::vector<DatafriendWebCppTriple> remove, add;
};
inline DatafriendWebCppBytes datafriend_web_cpp_entity_value(uint64_t id) {
  detail::datafriend_web_cpp_valid_entity(id);
  DatafriendWebProtocolCppWriter w;
  w.u8(6);
  w.u64(id);
  return w.data;
}
inline DatafriendWebCppBytes datafriend_web_cpp_encode_fact(uint64_t key, std::string_view v) {
  if (v.size() > 65527)
    throw std::length_error("oversized value");
  DatafriendWebProtocolCppWriter w;
  w.u64(datafriend_web_hash_record(key, v.data(), v.size()));
  w.data.append(v);
  return w.data;
}
inline DatafriendWebCppBytes datafriend_web_cpp_decode_fact(uint64_t key, std::string_view record) {
  if (record.size() < 8 || record.size() > 65535)
    throw std::length_error("invalid fact record size");
  DatafriendWebProtocolCppReader r{record};
  auto hash = r.u64();
  if (hash != datafriend_web_hash_record(key, r.data.data(), r.data.size()))
    throw std::invalid_argument("fact fingerprint mismatch");
  return DatafriendWebCppBytes(r.data);
}
inline DatafriendWebCppBytes datafriend_web_cpp_encode_entity(uint64_t id, const DatafriendWebCppEntityRecord &record) {
  detail::datafriend_web_cpp_valid_entity(id);
  DatafriendWebProtocolCppWriter w;
  w.u8(1);
  w.u32(uint32_t(record.size()));
  for (auto &[a, v] : record) {
    if (a.empty() || a.size() > 1024 || v.size() > 65527)
      throw std::length_error("invalid attribute or oversized value");
    w.blob(a);
    w.blob(v);
  }
  DatafriendWebProtocolCppWriter out;
  out.u64(datafriend_web_hash_record(id, w.data.data(), w.data.size()));
  out.data += w.data;
  return out.data;
}
inline DatafriendWebCppEntityRecord datafriend_web_cpp_decode_entity(uint64_t id, std::string_view input) {
  detail::datafriend_web_cpp_valid_entity(id);
  if (input.size() > 64 * 1024 * 1024)
    throw std::length_error("oversized entity export");
  DatafriendWebProtocolCppReader r{input};
  auto hash = r.u64();
  if (hash != datafriend_web_hash_record(id, r.data.data(), r.data.size()))
    throw std::invalid_argument("entity fingerprint mismatch");
  if (r.u8() != 1)
    throw std::invalid_argument("unsupported entity codec");
  DatafriendWebCppEntityRecord out;
  std::string previous;
  auto n = r.count(8);
  for (uint32_t i = 0; i < n; ++i) {
    auto a = r.blob(), v = r.blob();
    if (a.empty() || a.size() > 1024 || v.size() > 65527 || (i && a <= previous))
      throw std::invalid_argument("invalid/noncanonical attributes");
    previous = a;
    out.emplace(std::move(a), std::move(v));
  }
  r.end();
  return out;
}
enum class DatafriendWebCppDurability { buffered = 0, synchronous = 1, asynchronous = 2 };
class DatafriendWebCppEngine {
  void *handle_ = nullptr;
  std::shared_ptr<DatafriendWebCppViewScope> scope_;
  static DatafriendWebProtocolCppWriter request(unsigned op) {
    DatafriendWebProtocolCppWriter w;
    w.u8(1);
    w.u8(uint8_t(op));
    return w;
  }
  DatafriendWebCppBytes call(const DatafriendWebProtocolCppWriter &w) {
    detail::DatafriendWebCppBuffer b;
    detail::datafriend_web_cpp_check(
        datafriend_web_call(handle_, reinterpret_cast<const uint8_t *>(w.data.data()), w.data.size(), &b.value),
        b);
    return b.take();
  }
  static void write_term(DatafriendWebProtocolCppWriter &w, const DatafriendWebCppTerm &t) {
    if (t.variable < -1 || t.variable >= 64)
      throw std::invalid_argument("query variable outside 0..63");
    w.u8(t.variable >= 0);
    if (t.variable >= 0)
      w.u8(uint8_t(t.variable));
    else
      w.blob(t.constant);
  }
  static void write_edit(DatafriendWebProtocolCppWriter &w, const DatafriendWebCppEdit &e) {
    for (auto *list : {&e.remove, &e.add}) {
      w.u32(uint32_t(list->size()));
      for (const auto &t : *list) {
        detail::datafriend_web_cpp_valid_entity(t.entity);
        if (t.attribute.empty() || t.attribute.size() > 1024 || t.value.size() > 65527)
          throw std::length_error("invalid attribute or oversized value");
        w.u64(t.entity);
        w.blob(t.attribute);
        w.blob(t.value);
      }
    }
  }
  std::vector<uint64_t> import(unsigned op,
                               const std::map<uint64_t, std::optional<DatafriendWebCppBytes>> &records) {
    auto w = request(op);
    w.u32(uint32_t(records.size()));
    for (auto &[id, v] : records) {
      w.u64(id);
      w.u8(v.has_value());
      if (v)
        w.blob(*v);
    }
    return detail::datafriend_web_cpp_changes(call(w));
  }
  std::map<uint64_t, DatafriendWebCppBytes> export_records(unsigned op) {
    auto b = call(request(op));
    DatafriendWebProtocolCppReader r{b};
    std::map<uint64_t, DatafriendWebCppBytes> out;
    auto n = r.count(12);
    while (n--) {
      auto id = r.u64();
      out.emplace(id, r.blob());
    }
    r.end();
    return out;
  }

public:
  explicit DatafriendWebCppEngine(const std::string &path, DatafriendWebCppDurability mode = DatafriendWebCppDurability::asynchronous,
                  size_t map_bytes = size_t(1) << 30, std::string name = "default")
      : scope_(std::make_shared<DatafriendWebCppViewScope>(name)) {
    detail::DatafriendWebCppBuffer b;
    handle_ = datafriend_web_open_sized(reinterpret_cast<const uint8_t *>(path.data()), path.size(),
                            reinterpret_cast<const uint8_t *>(name.data()), name.size(), int(mode),
                            map_bytes, &b.value);
    if (!handle_)
      throw std::runtime_error(b.take());
  }
  DatafriendWebCppEngine(const std::string &path, bool durable, size_t map_bytes = size_t(1) << 30,
         std::string name = "default")
      : DatafriendWebCppEngine(path, durable ? DatafriendWebCppDurability::synchronous : DatafriendWebCppDurability::buffered, map_bytes,
               std::move(name)) {}
  ~DatafriendWebCppEngine() { datafriend_web_close(handle_); }
  DatafriendWebCppEngine(const DatafriendWebCppEngine &) = delete;
  DatafriendWebCppEngine &operator=(const DatafriendWebCppEngine &) = delete;
  void *native_handle() const { return handle_; }
  std::pair<uint64_t, DatafriendWebCppQueryResult> subscribe(DatafriendWebCppQuery q) {
    auto w = request(1);
    w.u8(q.all);
    w.u32(uint32_t(q.clauses.size()));
    for (auto &c : q.clauses) {
      write_term(w, c.entity);
      w.blob(c.attribute);
      write_term(w, c.value);
    }
    w.u32(uint32_t(q.projection.size()));
    for (auto p : q.projection)
      w.u32(p);
    auto b = call(w);
    DatafriendWebProtocolCppReader r{b};
    auto id = r.u64();
    return {id, result(id)};
  }
  void unsubscribe(uint64_t id) {
    auto w = request(4);
    w.u64(id);
    call(w);
  }
  DatafriendWebCppQueryResult result(uint64_t id) {
    detail::DatafriendWebCppBuffer b;
    auto *p = datafriend_web_result(handle_, id, &b.value);
    if (!p)
      throw std::runtime_error(b.take());
    return {p, scope_};
  }
  std::vector<uint64_t> modify(DatafriendWebCppEdit e) {
    auto w = request(10);
    write_edit(w, e);
    return detail::datafriend_web_cpp_changes(call(w));
  }
  std::vector<uint64_t> modify(uint64_t id, DatafriendWebCppEdit e) {
    auto w = request(3);
    w.u64(id);
    write_edit(w, e);
    return detail::datafriend_web_cpp_changes(call(w));
  }
  std::vector<uint64_t> modify_many(std::vector<std::pair<uint64_t, DatafriendWebCppEdit>> batches) {
    auto w = request(8);
    w.u32(uint32_t(batches.size()));
    for (auto &[id, e] : batches) {
      w.u64(id);
      write_edit(w, e);
    }
    return detail::datafriend_web_cpp_changes(call(w));
  }
  uint64_t new_entity() {
    auto b = call(request(5));
    return DatafriendWebProtocolCppReader{b}.u64();
  }
  void flush() { call(request(11)); }
  std::vector<uint64_t> import_facts(std::map<uint64_t, std::optional<DatafriendWebCppBytes>> r) {
    return import(13, r);
  }
  std::map<uint64_t, DatafriendWebCppBytes> export_facts() { return export_records(12); }
  std::vector<uint64_t> import_entities(std::map<uint64_t, std::optional<DatafriendWebCppBytes>> r) {
    return import(7, r);
  }
  std::map<uint64_t, DatafriendWebCppBytes> export_entities() { return export_records(6); }
  uint64_t revision() { return datafriend_web_revision(handle_); }
  uint64_t last_recomputed() { return datafriend_web_recomputed(handle_); }
  std::string_view database_name() const { return scope_->name; }
  DatafriendWebCppBytes sync(unsigned op, std::string_view packet = {}) {
    auto w = request(14);
    w.u8(uint8_t(op));
    w.blob(packet);
    return call(w);
  }
  std::vector<uint64_t> sync_apply(std::string_view packet) {
    auto w = request(15);
    w.blob(packet);
    return detail::datafriend_web_cpp_changes(call(w));
  }
  void sync_track() { datafriend_web_track(handle_); }
  std::optional<DatafriendWebCppBytes> sync_delta(uint64_t after) {
    detail::DatafriendWebCppBuffer b;
    int rc = datafriend_web_delta(handle_, after, &b.value);
    if (rc == 2)
      return {};
    detail::datafriend_web_cpp_check(rc, b);
    return b.take();
  }
  std::optional<std::vector<uint64_t>> sync_apply_delta(std::string_view packet) {
    detail::DatafriendWebCppBuffer b;
    int rc = datafriend_web_apply_delta(handle_, reinterpret_cast<const uint8_t *>(packet.data()),
                            packet.size(), &b.value);
    if (rc == 2)
      return {};
    detail::datafriend_web_cpp_check(rc, b);
    return detail::datafriend_web_cpp_changes(b.view());
  }
#ifdef DATAFRIEND_TESTING
  void fail_next_commit_for_testing() { datafriend_web_test_commit_failure(handle_); }
  void fail_flush_for_testing(bool fail) { datafriend_web_test_flush_failure(handle_, fail); }
  uint64_t flush_attempts_for_testing() { return datafriend_web_test_flush_attempts(handle_); }
#endif
};
} // namespace datafriend
