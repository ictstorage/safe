#ifndef PAGEHEAP_HH
#define PAGEHEAP_HH

#include <pthread.h>
#include <set>
#include <cstdint>
#include "slab.hh"
#include "common/macros.hh"

namespace mm {

class PageHeap {
public:
    PageHeap(uint64_t max_pages_usage, uint32_t max_small_slab_pages, uint32_t min_mmap_pages)
        : max_pages_usage_(max_pages_usage),
        max_small_slab_pages_(max_small_slab_pages), min_mmap_pages_(min_mmap_pages), used_pages_(0) {
            pageheap_lock = pthread_spin_init(&pageheap_lock, PTHREAD_PROCESS_PRIVATE);
        }
    ~PageHeap();
    DISALLOW_COPY_AND_MOVE(PageHeap);

    // Allocate a slab with num_pages pages.
    // If num_pages > max_small_slab_pages_, then allocate a large slab.
    // Otherwise, allocate a small slab.
    Slab* allocate_slab(uint32_t num_pages);

    // Allocate a small slab with slab_nums slabs, each slab has num_pages pages.
    // Return slab array of the small slabs.
    Slab* batch_allocate_small_slabs(uint32_t slab_nums, uint32_t num_pages);
    void release_slab(Slab* slab);

private:
    // Page size is defined by SAFE, not by system-defined 4KB page
    const uint32_t max_small_slab_pages_; // 128 default
    const uint64_t min_mmap_pages_; // 2MB hugepage default
    const uint64_t max_pages_usage_;

    Slab** free_small_slab_list;
    uint64_t used_pages_;
    std::set<Slab*, SlabComparatorWithSize> free_large_slab_set;

    // Same as TCMalloc, PageHeap uses a global spinlock to protect the data structures
    pthread_spinlock_t pageheap_lock;
    // TODO: add pagemap
    // PageMap pagemap; // read without lock, write requires lock
    // std::set<typename Key, typename Compare, typename Allocator> free_large_slab_set;

    // Allocate_large_slab from large_slab_set
    // If no available slab, then request system
    // If system hugepages used up, then return nullptr
    Slab* allocate_large_slab(uint32_t num_pages);

    // Find slab not smaller than num_pages.
    Slab* find_free_small_slab(uint32_t num_pages);

    // Merge adjacent slabs.
    void merge_adjacent_slabs(Slab* slab);

    // Split slab into splits_num slabs with num_pages, and put back rest slabs.
    // Return the slab array of the splits.
    Slab* split_slab(Slab* slab, uint32_t num_pages, uint32_t splits_num);
};

} // namespace mm

#endif // PAGEHEAP_HH