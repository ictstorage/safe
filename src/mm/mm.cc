#include "common/debug_assert.hh"
#include "mm/global_slab_cache.hh"
#include "mm/pageheap.hh"
#include "mm/sizemap.hh"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <pthread.h>
#include <sys/types.h>
#include <vector>
namespace mm {

const SizeMap size_map;
GlobalSlabCache global_slab_cache;
PageHeap *l_pageheap;
std::vector<PageHeap *> r_pageheaps;

//==============================================================================
// Slab ID
// NOTE: slab id is a global unique id used outside of Slab class
// It is embedded in the pointer content, for runtime to find Slab* by slab id
// Slab id is assigned by the runtime, and should be unique
// Only remote slab has slab id
pthread_spinlock_t slabid_to_slab_map_lock;
std::unordered_map<uint64_t, Slab *> slabid_to_slab_map;
std::atomic<uint64_t> remote_slab_id_counter;
//==============================================================================

// Add new slab to slabid_to_slab_map
void add_slab_to_map(uint64_t slab_id, Slab *slab) {
    pthread_spin_lock(&slabid_to_slab_map_lock);
    slabid_to_slab_map[slab_id] = slab;
    // printf("add_slab_to_map: slab_id: %lu, slab: %p\n", slab_id, slab);
    pthread_spin_unlock(&slabid_to_slab_map_lock);
}

// Find slab by slab_id
Slab *find_slab_and_remove(uint64_t slab_id) {
    pthread_spin_lock(&slabid_to_slab_map_lock);
    auto it = slabid_to_slab_map.find(slab_id);
    if (it == slabid_to_slab_map.end()) {
        // printf("find_slab_and_remove: slab_id: %lu, slab not found\n", slab_id);
        pthread_spin_unlock(&slabid_to_slab_map_lock);
        return nullptr;
    }
    auto slab = it->second;
    slabid_to_slab_map.erase(it);
    // printf("find_slab_and_remove: slab_id: %lu, slab: %p\n", slab_id, slab);
    pthread_spin_unlock(&slabid_to_slab_map_lock);
    return slab;
}

// Find slab by slab_id
Slab *find_slab(uint64_t slab_id) {
    pthread_spin_lock(&slabid_to_slab_map_lock);
    auto it = slabid_to_slab_map.find(slab_id);
    if (it == slabid_to_slab_map.end()) {
        // printf("find_slab_and_remove: slab_id: %lu, slab not found\n", slab_id);
        pthread_spin_unlock(&slabid_to_slab_map_lock);
        return nullptr;
    }
    auto slab = it->second;
    // printf("find_slab_and_remove: slab_id: %lu, slab: %p\n", slab_id, slab);
    pthread_spin_unlock(&slabid_to_slab_map_lock);
    return slab;
}

uint64_t get_new_remote_slab_id() {
    return remote_slab_id_counter.fetch_add(1);
}

void init_slab_map() {
    if (pthread_spin_init(&slabid_to_slab_map_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
        DEBUG_PANIC("Failed to initialize slabid_to_slab_map lock");
    }
    slabid_to_slab_map.clear();
    remote_slab_id_counter.store(0);
}

} // namespace mm