#ifndef SLABCACHE_HH
#define SLABCACHE_HH

#include "common/macros.hh"
#include "common/normal_list.hh"
#include "mm/slab.hh"
#include <cstdint>
#include <vector>

// Thread safe slab cache for small objects
class ThreadSlabCache {
public:
    ThreadSlabCache(uint32_t size_class_num) : size_class_num_(size_class_num),
    ordered_slab_lists_(size_class_num), slab_nums_(size_class_num),last_positions_(size_class_num) {}
    ~ThreadSlabCache();
    DISALLOW_COPY_AND_MOVE(ThreadSlabCache);

    void *allocate_object(uint32_t size_class);
    void deallocate_object(uint32_t size_class, void *ptr);

private:
    struct LastPosition {
        common::LinkedListNode<mm::Slab*> *last_slab = nullptr; // last slab used for allocation
        uint32_t slot_idx = 0xFFFFFFFF; // last slot index used for allocation
    };

    // small slab lists
    const uint32_t size_class_num_;
    std::vector<common::LinkedList<mm::Slab*>> ordered_slab_lists_;
    std::vector<uint32_t> slab_nums_;
    std::vector<LastPosition> last_positions_;
    uint32_t slow_start(uint32_t size_class);
};


#endif // SLABCACHE_HH