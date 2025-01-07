#include "common/debug_info.hh"
#include "mm/mm.hh"
#include "mm/pageheap.hh"
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <chrono>
#include <ctime>
#include <iostream>
#include <vector>

mm::PageHeap* pageheap = nullptr;

bool test_allocate_large_slabs() {
    srand(time(nullptr));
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
    auto res = pageheap->check_pagemap_integrity();
    if (!res) {
        common::error("Check_pagemap_integrity failed!!");
    }
    return res;
}

bool test_allocate_and_free_slabs_randomly() {
    srand(time(nullptr));
    std::vector<mm::Slab*> slab_arr;
    // Record time for each operation
    std::vector<uint64_t> time_arr;
    for (uint32_t i = 0; i < 10000; i++) {
        auto start = std::chrono::high_resolution_clock::now();
        uint32_t num_pages = 128 + uint32_t(rand() % 256);
        uint32_t slab_nums = 1 + uint32_t(rand() % 50);
        uint32_t got = 0;
        mm::Slab* slabs[slab_nums];
        pageheap->batch_allocate_small_slabs(slab_nums, num_pages, &got, slabs);
        if (got != slab_nums) {
            return false;
        }
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start);
        time_arr.push_back(duration.count());
        for (uint32_t j = 0; j < slab_nums; j++) {
            if (slabs[j]->get_num_pages() != num_pages) {
                common::error("allocate_and_free_slabs_randomly: num_pages mismatch, expected %u, got %u", num_pages, slabs[j]->get_num_pages());
                return false;
            }
            slab_arr.push_back(slabs[j]);
        }

        uint32_t free_slab_nums = 1 + uint32_t(rand() % slab_arr.size());
        for (uint32_t j = 0; j < free_slab_nums; j++) {
            uint32_t idx = rand() % slab_arr.size();
            pageheap->release_slab(slab_arr[idx]);
            slab_arr.erase(slab_arr.begin() + idx);
        }

        auto res = pageheap->check_pagemap_integrity();
        if (!res) {
            common::error("Check_pagemap_integrity failed!!");
            return false;
        }
    }
    uint64_t total_time = 0;
    for (uint64_t t : time_arr) {
        // convert ns to us
        total_time += t / 1000;
    }
    std::cout << "Average time for each operation: " << (double)total_time / time_arr.size() << " us" << std::endl;
    return true;
}


int main() {
    uint64_t max_pages_usage = 10 * GiB / mm::page_size_;
    uint32_t max_small_slab_pages = 128;
    uint32_t min_mmap_pages = 2 * MiB / mm::page_size_;

    pageheap = new mm::PageHeap(max_pages_usage, max_small_slab_pages, min_mmap_pages);

    bool res = false;

    res = test_allocate_large_slabs();
    if (res) {
        std::cout << "large slab allocation test passed" << std::endl;
    } else {
        std::cout << "large slab allocation test failed" << std::endl;
    }

    res = test_allocate_and_free_slabs_randomly();
    if (res) {
        std::cout << "allocate and free slabs randomly test passed" << std::endl;
    } else {
        std::cout << "allocate and free slabs randomly test failed" << std::endl;
    }

    delete pageheap;
    return 0;

}