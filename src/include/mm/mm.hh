#ifndef MM_HH
#define MM_HH

#include "common/debug_info.hh"
#include "mm/global_slab_cache.hh"
#include "mm/pageheap.hh"
#include "mm/slab.hh"
#include "mm/thread_slab_cache.hh"
#include "swap/ec_stripe.hh"
#include <atomic>
#include <cstdint>
#include <pthread.h>
#include <unordered_map>
#include <vector>

namespace mm {

extern PageHeap *l_pageheap;
extern std::vector<PageHeap *> r_pageheaps;
extern thread_local ThreadSlabCache *l_thread_slab_cache;

// Add new slab to slabid_to_slab_map
void add_slab_to_map(uint64_t slab_id, Slab *slab);
// Find slab by slab_id and remove it from slabid_to_slab_map
Slab *find_slab_and_remove(uint64_t slab_id);
void init_slab_map();
uint64_t get_new_remote_slab_id();

inline void report_memory_statistics() {
    auto _l = l_pageheap->get_mmaped_and_free_page_num();
    auto l_mmaped = _l.first;
    auto l_free = _l.second;
    uint64_t r_mmaped = 0, r_free = 0;
    uint64_t parity_pages_num_ = 0;
    uint64_t data_pages_num_ = 0;
    for (auto &pageheap : r_pageheaps) {
        auto _r = pageheap->get_mmaped_and_free_page_num();
        r_mmaped += _r.first;
        r_free += _r.second;
        if (pageheap->get_node_id() >= ec::ec_k) {
            parity_pages_num_ += _r.first - _r.second;
        } else {
            data_pages_num_ += _r.first - _r.second;
        }
    }

    auto g_stat = global_slab_cache.report_statistics();
    auto hot = g_stat.hot_slabs_count;
    auto cold = g_stat.cold_slabs_count;
    auto other = g_stat.other_slabs_count;

    common::info("==============================================================");
    common::info("Local mmaped pages: %ld, free pages: %ld", l_mmaped, l_free);
    common::info("Remote mmaped pages: %ld, data pages: %ld, parity_pages %ld", r_mmaped, data_pages_num_, parity_pages_num_);
    common::info("Local Ratio: %f", (double)((l_mmaped - l_free)) / (l_mmaped + data_pages_num_));
    common::info("Hot slabs: %ld, Local Cold slabs: %ld, Other slabs: %ld", hot, cold, other);
    common::info("Hot/Cold: %f", (double)(hot + other) / (cold + r_mmaped - r_free - parity_pages_num_));
    common::info("==============================================================");
}

} // namespace mm

#endif // MM_HH