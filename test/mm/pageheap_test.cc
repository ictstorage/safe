#include "common/debug_info.hh"
#include "mm/mm.hh"
#include "mm/pageheap.hh"
#include <cassert>
#include <iostream>

mm::PageHeap* pageheap = nullptr;

bool test_allocate_large_slabs() {
    for (uint32_t i = 0; i < 100; i++) {
        uint32_t num_pages = 128 + uint32_t(rand() % 256);
        mm::Slab* slab = pageheap->allocate_slab(num_pages);
        if (slab == nullptr) {
            return false;
        }
        if (slab->get_num_pages() != num_pages) {
            common::error("allocate_large_slabs: num_pages mismatch, expected %u, got %u", num_pages, slab->get_num_pages());
            return false;
        }
    }
    return true;
}

bool test_allocate_and_free_large_slabs_randomly() {
    // report memory ulitization to check if memory is released properly
    // report fragmentation to check if memory is merged properly

}


int main() {
    // Use 50GB memory for testing
    uint64_t max_pages_usage = 50 * GiB / mm::page_size_;
    uint32_t max_small_slab_pages = 128;
    uint32_t min_mmap_pages = 2 * MiB / mm::page_size_;

    pageheap = new mm::PageHeap(max_pages_usage, max_small_slab_pages, min_mmap_pages);

    bool res = false;

    res = test_allocate_large_slabs();
    if (res) {
        std::cout << "large slab merge test passed" << std::endl;
    } else {
        std::cout << "large slab merge test failed" << std::endl;
    }

    delete pageheap;
    return 0;

}