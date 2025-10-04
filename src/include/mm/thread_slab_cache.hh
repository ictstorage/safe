#ifndef SLABCACHE_HH
#define SLABCACHE_HH

#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/macros.hh"
#include "common/normal_list.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "mm/slab.hh"
#include <cstdint>
#include <vector>

namespace mm {

struct Object {
    void *ptr;
    uint32_t lkey;
};

struct breakdown_memory_alloc {
    uint64_t wait_time;
    std::chrono::high_resolution_clock::time_point start_alloc;
    std::chrono::high_resolution_clock::time_point end_alloc;
};

// Thread safe slab cache for small objects
class ThreadSlabCache {
public:
    ThreadSlabCache() = delete;
    ThreadSlabCache(uint32_t size_class_num, PageHeap *pageheap,
                    uint64_t max_cache_size_per_size_class = 256 * KiB)
                    // uint64_t max_cache_size_per_size_class = 1 * MiB)
                    : size_class_num_(size_class_num),
                      ordered_slab_lists_(size_class_num),
                      slab_nums_(size_class_num),
                      last_positions_(size_class_num),
                      batch_size_(size_class_num),
                      pageheap_(pageheap)
    {
        for (uint32_t i = 0; i < size_class_num; i++) {
            slab_nums_[i] = 0;
        }

        for (uint32_t i = 0; i < size_class_num; i++) {
            batch_size_[i] = 1;
        }

        auto max_pages_num_per_size_class = max_cache_size_per_size_class / mm::page_size_;
        for (uint32_t i = 0; i < size_class_num; i++) {
            max_slab_num_per_size_class_.push_back(max_pages_num_per_size_class / size_map.class_to_pages(i));
        }

        prev_slab_used_up_time_.resize(size_class_num);
        batch_start_time_.resize(size_class_num);
        batch_end_time_.resize(size_class_num);
        for (uint32_t i = 0; i < size_class_num; i++) {
            prev_slab_used_up_time_[i] = 0;
            batch_start_time_[i] = 0;
            batch_end_time_[i] = 0;
        }
    }
    ~ThreadSlabCache() {
        // TODO: move all slabs to global slab list
        // Not implemented yet
    }

    DISALLOW_COPY_AND_MOVE(ThreadSlabCache);


    // Allocate object, return nullptr if not found available space.
    // But it can be called in a loop to get the object after available slabs
    // are reclaimed.
    // Need a timeout if call this function in a loop.
    void *allocate_object(uint32_t size_class);
    Object allocate_object_with_lkey(uint32_t size_class, breakdown_memory_alloc *breakdown = nullptr);

    void *allocate_object_from_local(uint32_t size_class);
    void deallocate_object(uint32_t size_class, void *ptr);
    Slab *allocate_slab(uint32_t size_class, breakdown_memory_alloc *breakdown = nullptr);

private:
    struct LastPosition {
        common::LinkedListNode<Slab*> *last_slab = nullptr; // last slab used for allocation
        uint32_t slot_idx = 0xFFFFFFFFULL; // last slot index used for allocation
    };

    // small slab lists
    const uint32_t size_class_num_;
    std::vector<common::LinkedList<Slab*>> ordered_slab_lists_;
    std::vector<uint32_t> slab_nums_;
    std::vector<uint32_t> batch_size_;
    std::vector<LastPosition> last_positions_;
    std::vector<int> max_slab_num_per_size_class_;
    PageHeap *pageheap_;

    // Used for update batch_size_
    std::vector<uint64_t> prev_slab_used_up_time_;
    std::vector<uint64_t> batch_start_time_;
    std::vector<uint64_t> batch_end_time_;

    // Allocate object from thread slab cache only
    Object allocate_object_locally(uint32_t size_class);

    Slab *allocate_slab_from_pageheap(uint32_t size_class, breakdown_memory_alloc *breakdown = nullptr);
};
extern double alloc_threshold;

} // namespace mm

#endif // SLABCACHE_HH