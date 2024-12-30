#include "mm/pageheap.hh"
#include "common/debug_info.hh"
#include <pthread.h>

namespace mm {

Slab* PageHeap::allocate_slab(uint32_t num_pages) {
    pthread_spin_lock(&pageheap_lock);
    Slab* slab = nullptr;
    if (num_pages > max_small_slab_pages_) {
        slab = allocate_large_slab(num_pages);
        if (slab == nullptr) {
            common::error("Failed to allocate large slab with %d pages", num_pages);
        }
        pthread_spin_unlock(&pageheap_lock);
        return slab;
    }

    // If the requested slab is small, try to find a free slab not smaller than num_pages
    // in the free_small_slab_list.
    slab = find_free_small_slab(num_pages);
    if (slab == nullptr) {
        // If no available slab is found, request a large slab.
        slab = allocate_large_slab(num_pages);
        if (slab == nullptr) {
            common::error("Failed to allocate large slab with %d pages", num_pages);
        }
        pthread_spin_unlock(&pageheap_lock);
        return slab;
    }

    if (slab->get_num_pages() > num_pages) {
        // If the found slab is larger than the requested slab, split the slab.
        slab = split_slab(slab, num_pages, 1);
    }
    pthread_spin_unlock(&pageheap_lock);
    return slab;
}

Slab* PageHeap::allocate_large_slab(uint32_t num_pages) {
    // Function body to be implemented

    return nullptr;
}

Slab* PageHeap::find_free_small_slab(uint32_t num_pages) {
    // Function body to be implemented
    return nullptr;
}

void PageHeap::merge_adjacent_slabs(Slab* slab) {
    // Function body to be implemented
}

// ...existing code...

} // namespace mm
