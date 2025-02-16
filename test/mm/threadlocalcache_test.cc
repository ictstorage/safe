#include <iostream>
#include "common/debug_info.hh"
#include "mm/mm.hh"
#include "mm/pagemap.hh"

int main() {
    uint64_t max_pages_usage = 10 * GiB / mm::page_size_;
    uint32_t max_small_slab_pages = 128;
    uint32_t min_mmap_pages = 2 * MiB / mm::page_size_;

    mm::l_pageheap = new mm::PageHeap(max_pages_usage, max_small_slab_pages, min_mmap_pages);

    DEBUG_ASSERT(mm::l_thread_slab_cache == nullptr, "Thread slab cache should be nullptr");
    mm::l_thread_slab_cache = new mm::ThreadSlabCache(mm::size_map.get_size_class_num(), mm::l_pageheap);
    mm::l_thread_slab_cache->allocate_object(0);
    mm::l_thread_slab_cache->allocate_object(1);

    // Test 1: Allocate object from thread slab cache only
    {
        // Allocate 100 size class 0 objects and 100 size class 1 objects
        void* obj0 = nullptr;
        void* obj1 = nullptr;
        int failed = 0;
        for (int i = 0; i < 100; i++) {
            obj0 = mm::l_thread_slab_cache->allocate_object_locally(0);
            obj1 = mm::l_thread_slab_cache->allocate_object_locally(1);
            if (obj0 == nullptr || obj1 == nullptr) {
                failed = 1;
                break;
            }
        }

        if (failed) {
            common::info("Test 1: Allocate object from thread slab cache only failed");
        } else {
            common::info("Test 1: Allocate object from thread slab cache only passed");
        }

    }

    return 0;
}
