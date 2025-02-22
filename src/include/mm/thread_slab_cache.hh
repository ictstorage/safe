#ifndef SLABCACHE_HH
#define SLABCACHE_HH

#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/macros.hh"
#include "common/normal_list.hh"
#include "mm/config.hh"
#include "mm/pageheap.hh"
#include "mm/slab.hh"
#include <cstdint>
#include <vector>

namespace mm {


// Thread safe slab cache for small objects
class ThreadSlabCache {
public:
    ThreadSlabCache() = delete;
    ThreadSlabCache(uint32_t size_class_num,
                    PageHeap *pageheap)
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

        // 128 KiB for each size class default
        auto max_pages_num_per_size_class = 256 * KiB / mm::page_size_;
        for (uint32_t i = 0; i < size_class_num; i++) {
            max_slab_num_per_size_class_.push_back(max_pages_num_per_size_class / size_map.class_to_pages(i));
        }
    }

    ThreadSlabCache(uint32_t size_class_num,
                    uint64_t max_cache_size_per_size_class,
                    PageHeap *pageheap)
                    : size_class_num_(size_class_num),
                      ordered_slab_lists_(size_class_num),
                      slab_nums_(size_class_num),
                      last_positions_(size_class_num),
                      batch_size_(size_class_num),
                      pageheap_(pageheap)
    {
      DEBUG_ASSERT(
          max_cache_size_per_size_class <=
              size_map.class_to_pages(size_map.get_size_class_num() - 1) *
                  mm::page_size_,
          "Max cache size is too large");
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
    }
    ~ThreadSlabCache() {}; // Not implemented yet
    DISALLOW_COPY_AND_MOVE(ThreadSlabCache);


    // Allocate object, return nullptr if not found available space.
    // But it can be called in a loop to get the object after available slabs
    // are reclaimed.
    // Need a timeout if call this function in a loop.
    void *allocate_object(uint32_t size_class);

    void *allocate_object_from_local(uint32_t size_class);
    void deallocate_object(uint32_t size_class, void *ptr);

private:
    struct LastPosition {
        common::LinkedListNode<Slab*> *last_slab = nullptr; // last slab used for allocation
        uint32_t slot_idx = 0xFFFFFFFF; // last slot index used for allocation
    };

    // small slab lists
    const uint32_t size_class_num_;
    std::vector<common::LinkedList<Slab*>> ordered_slab_lists_;
    std::vector<uint32_t> slab_nums_;
    std::vector<uint32_t> batch_size_;
    std::vector<LastPosition> last_positions_;
    std::vector<int> max_slab_num_per_size_class_;
    uint32_t slow_start(uint32_t size_class);
    PageHeap *pageheap_;

    // Allocate object from thread slab cache only
    void *allocate_object_locally(uint32_t size_class);
};

} // namespace mm

#endif // SLABCACHE_HH