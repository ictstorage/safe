#ifndef MM_HH
#define MM_HH

#include "mm/pageheap.hh"
#include "mm/slab.hh"
#include "mm/thread_slab_cache.hh"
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
// Remove slab from slabid_to_slab_map
void remove_slab_from_map(uint64_t slab_id);
// Find slab by slab_id
Slab *find_slab(uint64_t slab_id);
void init_slab_map();
uint64_t get_new_remote_slab_id();

} // namespace mm

#endif // MM_HH