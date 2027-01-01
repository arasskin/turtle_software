// C++ ownership and container adapter for Littlebear's shared C99 wide tree.
#pragma once
#include "containers_tree.h"
#include "datafriend_web_tree_allocator.h"
#include <algorithm>
#include <bit>
#include <optional>
#include <stdexcept>
#include <vector>
inline bool operator==(const ContainersRecord &a, const ContainersRecord &b) {
  return a.key == b.key && a.value == b.value && a.hash == b.hash;
}
namespace datafriend {
using DatafriendWebCppRecord = ContainersRecord;
struct DatafriendWebCppKeyRange {
  uint64_t low = 0;
  std::optional<uint64_t> high;
  bool contains(uint64_t k) const { return k >= low && (!high || k < *high); }
  bool empty() const { return high && low >= *high; }
};
using DatafriendWebCppRangeSummary = ContainersSummary;
template <class Allocator = DatafriendWebCppMallocNodes, bool TrackAllocations = true> class DatafriendWebCppBasicWideTree {
  Allocator allocator_;
  ContainersTreeStats stats_{};
  ContainersTree tree_{};
  static void *allocate(void *p, unsigned, size_t n) {
    try {
      return static_cast<Allocator *>(p)->allocate(n);
    } catch (const std::bad_alloc &) {
      return nullptr;
    }
  }
  static void release(void *p, unsigned, void *memory, size_t n) {
    static_cast<Allocator *>(p)->deallocate(memory, n);
  }
  static ContainersRange bounds(DatafriendWebCppKeyRange r) { return {r.low, r.high.value_or(0), r.high.has_value()}; }
  static DatafriendWebCppRecord convert(ContainersRecord r) { return {r.key, r.value, r.hash}; }

public:
  struct DatafriendWebCppState {
    ContainersNode *root = nullptr;
    unsigned rank = 0;
  };
  using DatafriendWebCppKeyHashFn = uint64_t (*)(uint64_t);
  using DatafriendWebCppAllocationStats = ContainersTreeStats;
  explicit DatafriendWebCppBasicWideTree(DatafriendWebCppKeyHashFn hash, Allocator allocator = {})
      : allocator_(std::move(allocator)) {
    if (!hash)
      throw std::invalid_argument("key hash required");
    tree_.key_hash = hash;
    tree_.allocator = {&allocator_, allocate, release};
    if constexpr (TrackAllocations)
      tree_.stats = &stats_;
  }
  ~DatafriendWebCppBasicWideTree() { containers_tree_destroy(&tree_); }
  DatafriendWebCppBasicWideTree(const DatafriendWebCppBasicWideTree &) = delete;
  DatafriendWebCppBasicWideTree &operator=(const DatafriendWebCppBasicWideTree &) = delete;
  uint64_t size() const { return containers_node_count(tree_.root); }
  uint64_t fingerprint() const { return containers_node_hash(tree_.root); }
  const DatafriendWebCppAllocationStats &allocations() const { return stats_; }
  const Allocator &allocator() const { return allocator_; }
  void adopt_state(DatafriendWebCppState s) {
    assert(!tree_.root);
    tree_.root = s.root;
    tree_.rank = s.rank;
  }
  DatafriendWebCppState take_state() {
    DatafriendWebCppState s{tree_.root, tree_.rank};
    tree_.root = nullptr;
    tree_.rank = 0;
    return s;
  }
  std::optional<DatafriendWebCppRecord> get(uint64_t k) const {
    ContainersRecord r;
    if (containers_tree_get(&tree_, k, &r))
      return convert(r);
    return {};
  }
  bool set(DatafriendWebCppRecord r) {
    int rc = containers_tree_set(&tree_, {r.key, r.value, r.hash});
    if (rc < 0)
      throw std::bad_alloc();
    return rc != 0;
  }
  bool replace_existing(DatafriendWebCppRecord r) {
    return containers_node_replace(tree_.root, tree_.rank, {r.key, r.value, r.hash});
  }
  bool erase(uint64_t k) {
    int rc = containers_tree_erase(&tree_, k);
    if (rc < 0)
      throw std::bad_alloc();
    return rc != 0;
  }
  DatafriendWebCppRangeSummary summarize(DatafriendWebCppKeyRange r) const { return containers_tree_summary(&tree_, bounds(r)); }
  std::optional<DatafriendWebCppRecord> select(uint64_t n) const {
    ContainersRecord r;
    if (containers_tree_select(&tree_, n, &r))
      return convert(r);
    return {};
  }
  std::vector<DatafriendWebCppRecord> list(DatafriendWebCppKeyRange r, size_t limit) const {
    const size_t count = std::min<uint64_t>(limit, summarize(r).count);
    std::vector<DatafriendWebCppRecord> out(count);
    const size_t used = containers_tree_list(&tree_, bounds(r), out.data(), count);
    out.resize(used);
    return out;
  }
  template <class F> void for_each(F &&f) const { visit(tree_.root, tree_.rank, f); }
  std::vector<uint64_t> cuts(DatafriendWebCppKeyRange r, size_t fanout) const {
    std::vector<uint64_t> out;
    auto n = summarize(r).count;
    if (n < 2 || fanout < 2)
      return out;
    fanout = std::min<uint64_t>(fanout, n);
    auto start = containers_tree_prefix(&tree_, r.low).count;
    for (size_t i = 1; i < fanout; ++i)
      out.push_back(select(start + (n / fanout) * i + std::min<uint64_t>(i, n % fanout))->key);
    return out;
  }
  void validate() const {
    if (!containers_tree_validate(&tree_))
      throw std::logic_error("wide tree invariant");
  }
  uint64_t shape_digest() const { return containers_tree_shape(tree_.root, tree_.rank); }

private:
  template <class F> static void visit(const ContainersNode *n, unsigned rank, F &f) {
    if (!n)
      return;
    if (rank) {
      for (size_t i = 0; i < n->size; i += 2)
        visit(containers_cdata(n)[i].child, rank - 1, f);
    } else
      for (size_t i = 0; i < n->size; i += 3)
        f(convert(containers_entry(n, i)));
  }
};
using DatafriendWebCppWideTree = DatafriendWebCppBasicWideTree<>;
using DatafriendWebCppSlabWideTree = DatafriendWebCppBasicWideTree<DatafriendWebCppSlabNodes>;
} // namespace datafriend
