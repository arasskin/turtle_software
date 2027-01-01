#pragma once
#include "containers_pool.h"
#include <memory>
#include <utility>
namespace datafriend {
struct DatafriendWebCppMallocNodes {
  void *allocate(size_t bytes) { return malloc(bytes); }
  void deallocate(void *p, size_t) { free(p); }
};
class DatafriendWebCppSlabPool : public ContainersPool {
public:
  using DatafriendWebCppSystemAllocateFn = ContainersAllocateFn;
  using DatafriendWebCppStatistics = ContainersPoolStats;
  static constexpr size_t chunk_bytes = CT_CHUNK_BYTES, max_slab_bytes = CT_MAX_SLAB_BYTES;
  explicit DatafriendWebCppSlabPool(DatafriendWebCppSystemAllocateFn fn = containers_system_allocate) { containers_pool_init(this, fn); }
  DatafriendWebCppSlabPool(const DatafriendWebCppSlabPool &) = delete;
  DatafriendWebCppSlabPool &operator=(const DatafriendWebCppSlabPool &) = delete;
  ~DatafriendWebCppSlabPool() { containers_pool_destroy(this); }
  const DatafriendWebCppStatistics &stats() const { return ContainersPool::stats; }
  void *allocate(size_t n) { return containers_pool_allocate(this, n); }
  void deallocate(void *p, size_t n) { containers_pool_deallocate(this, p, n); }
  void trim() { containers_pool_trim(this); }
};
struct DatafriendWebCppSlabNodes {
  std::unique_ptr<DatafriendWebCppSlabPool> owner;
  DatafriendWebCppSlabPool *pool;
  DatafriendWebCppSlabNodes() : owner(std::make_unique<DatafriendWebCppSlabPool>()), pool(owner.get()) {}
  explicit DatafriendWebCppSlabNodes(DatafriendWebCppSlabPool &p) : pool(&p) {}
  DatafriendWebCppSlabNodes(DatafriendWebCppSlabNodes &&) = default;
  void *allocate(size_t n) { return pool->allocate(n); }
  void deallocate(void *p, size_t n) { pool->deallocate(p, n); }
};
} // namespace datafriend
