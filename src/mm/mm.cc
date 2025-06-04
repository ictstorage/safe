#include "common/concurrent_map.hh"
#include "common/debug_assert.hh"
#include "mm/global_slab_cache.hh"
#include "mm/pageheap.hh"
#include "mm/remote_slab_list.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <pthread.h>
#include <sys/types.h>
#include <tbb/concurrent_unordered_map.h>
#include <vector>
namespace mm {

const SizeMap size_map;
GlobalSlabCache global_slab_cache;
PageHeap *l_pageheap;
std::vector<PageHeap *> r_pageheaps;
std::vector<RemoteSlabLists *> r_slabs_lists;

//==============================================================================
// Slab ID
// NOTE: slab id is a global unique id used outside of Slab class
// It is embedded in the pointer content, for runtime to find Slab* by slab id
// Slab id is assigned by the runtime, and should be unique
// Only remote slab has slab id
common::ConcurrentMap<uint64_t, Slab *> slabid_to_slab_map;
std::atomic<uint64_t> remote_slab_id_counter;
//==============================================================================

// Add new slab to slabid_to_slab_map
void add_slab_to_map(uint64_t slab_id, Slab *slab) {
    slabid_to_slab_map.insert(slab_id, slab);
    // printf("add_slab_to_map: slab_id: %lu, slab: %p\n", slab_id, slab);
}

// Find slab by slab_id
// ENHANCE: Remove the lock from this function
Slab *find_slab(uint64_t slab_id) {
    Slab *slab = nullptr;
    auto res = slabid_to_slab_map.find(slab_id, slab);
    if(res == false) {
        // printf("find_slab_and_remove: slab_id: %lu, slab not found\n", slab_id);
        return nullptr;
    }
    DEBUG_ASSERT(slab, "Slab should not be null");
    return slab;
}

// Find slab by slab_id
Slab *find_slab_and_remove(uint64_t slab_id) {
    // ENHANCEME: How to gabage collect old slab ID?
    Slab *slab = nullptr;
    auto res = slabid_to_slab_map.obtain(slab_id, slab);
    if (res == common::ObtainRetCode::SUCCESS) {
        DEBUG_ASSERT(slab, "Slab should not be null");
    } else {
        DEBUG_ASSERT(!slab, "Slab should be null");
    }

    // printf("find_slab_and_remove: slab_id: %lu, slab: %p\n", slab_id, slab);
    return slab;
}

uint64_t get_new_remote_slab_id() {
    return remote_slab_id_counter.fetch_add(1);
}

void init_slab_map() {
    remote_slab_id_counter.store(0);
}

} // namespace mm