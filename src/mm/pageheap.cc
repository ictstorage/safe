#include "mm/pageheap.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm.hh"
#include "slab.hh"
#include <cstdint>
#include <pthread.h>
#include <sys/mman.h>

namespace mm {

Slab* PageHeap::allocate_slab(uint32_t num_pages) {
    pthread_spin_lock(&pageheap_lock);
    Slab *slab = nullptr;

    if (num_pages <= max_small_slab_pages_) {
        slab = find_free_small_slab(num_pages);
    }

    if (slab == nullptr) {
        slab = allocate_large_slab(num_pages);
        if (slab == nullptr) {
            common::error("Failed to allocate large slab with %d pages", num_pages);
        }
    }

    if (slab->get_num_pages() < num_pages) {
        common::error("Allocate large slab failed: requested %d pages, got %d pages", num_pages, slab->get_num_pages());
    } else if (slab->get_num_pages() > num_pages) {
        split_slab(&slab, num_pages, &slab, 1);
    }

    pthread_spin_unlock(&pageheap_lock);
    return slab;
}

Slab* PageHeap::allocate_large_slab(uint32_t num_pages) {
    // Find a free large slab not smaller than num_pages.
    Slab lb = Slab(nullptr, num_pages);
    auto it = free_large_slab_set.lower_bound(&lb);
    if (it != free_large_slab_set.end()) {
        Slab* slab = *it;
        free_large_slab_set.erase(it);
        free_pages_ -= slab->get_num_pages();
        return slab;
    }

    // If no available slab is found, request system.
    // If system hugepages used up, return nullptr.
    if (mmapped_pages_ + num_pages > max_pages_usage_) {
        return nullptr;
    }

    // Align to min_mmap_pages_
    auto aligned_num_pages = num_pages % min_mmap_pages_ == 0 ? num_pages : (num_pages / min_mmap_pages_ + 1) * min_mmap_pages_;
    auto memory_size = aligned_num_pages * mm::page_size_;
    auto hugepage_addr = mmap(nullptr, memory_size, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
    // If mmap failed, return nullptr.
    if (hugepage_addr == MAP_FAILED) {
        common::error("Failed to allocate hugepage with %d pages", aligned_num_pages);
        return nullptr;
    }
    // If mmap succeeded, return the new slab.
    auto new_slab = new Slab(hugepage_addr, aligned_num_pages);
    // Update used_pages_.
    mmapped_pages_ += aligned_num_pages;
    // Update pagemap.
    // TODO: add pagemap

    return new_slab;
}

void PageHeap::split_slab(Slab** slab, uint32_t num_pages, Slab** splits, uint32_t splits_num) {
    DEBUG_ASSERT(slab->get_num_pages() >= num_pages * splits_num, "Split slab failed: slab is too small");
    uint64_t start_addr = reinterpret_cast<uint64_t>((*slab)->get_start_addr());
    auto slab_num_pages = (*slab)->get_num_pages();

    // Need to delete the original slab firstly.
    // Because the splits may be the same pointer as slab.
    delete *slab;
    *slab = nullptr;

    // Split the slab into splits_num slabs with num_pages.
    for (uint32_t i = 0; i < splits_num; i++) {
        auto new_slab_start_addr = reinterpret_cast<void*>(start_addr + i * num_pages * mm::page_size_);
        splits[i] = new Slab(new_slab_start_addr, num_pages);
    }

    if (slab_num_pages == num_pages * splits_num) {
        return;
    }

    // Add back the rest slab.
    auto rest_slab_start_addr = reinterpret_cast<void*>(start_addr + splits_num * num_pages * mm::page_size_);
    auto rest_slab_num_pages = slab_num_pages - num_pages * splits_num;
    auto rest_slab = new Slab(rest_slab_start_addr, rest_slab_num_pages);
    if (rest_slab_num_pages > max_small_slab_pages_) {
        free_large_slab_set.insert(rest_slab);
    } else {
        // Add the rest slab to the free_small_slab_list.
        // TODO: add the rest slab to the free_small_slab_list.
        common::error("Not implemented yet");
    }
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
