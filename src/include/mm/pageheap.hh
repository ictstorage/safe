#ifndef PAGEHEAP_HH
#define PAGEHEAP_HH

#include <atomic>
#include <infiniband/verbs.h>
#include <mutex>
#include <pthread.h>
#include <set>
#include <cstdint>
#include <sys/types.h>
#include <unordered_map>
#include <utility>
#include <vector>
#include "common/debug_info.hh"
#include "common/normal_list.hh"
#include "mm/page.hh"
#include "mm/pagemap.hh"
#include "slab.hh"
#include "common/macros.hh"

namespace mm {

struct PageHeapStat {
    uint64_t free_pages;
    uint64_t used_pages;
    uint64_t mmapped_pages;
    uint64_t max_pages_usage;
    uint64_t released_amout = 0;
    uint64_t allocate_amount = 0;
};

#define BREAKDOWN_RELEASE_SLAB 0
#if (BREAKDOWN_RELEASE_SLAB)
    extern uint64_t batch_alloc_slab_failed_times;
    extern uint64_t batch_alloc_slab_success_times;
#endif

class PageHeap {
public:
    PageHeap(uint64_t max_pages_usage, uint32_t max_small_slab_pages, uint32_t least_mmap_pages, bool local_only = false, int node_id = -1)
        : max_pages_usage_(max_pages_usage),
        max_small_slab_pages_(max_small_slab_pages), least_mmap_pages_(least_mmap_pages), mmapped_pages_(0),
        free_pages_(0), pagemap(first_level_bit, second_level_bit, search_mem_limit_for_merge / mm::page_size_), free_small_slab_lists(max_small_slab_pages_),
        local_only(local_only), node_id_(node_id)
        {
            used_pages_.store(0);
            pthread_spin_init(&pageheap_lock, PTHREAD_PROCESS_PRIVATE);
            mmapped_area_ = new std::unordered_map<uint64_t, uint64_t>();
            mrs.clear();
            free_large_slab_num = 0;
            for (int i = 0; i < max_small_slab_pages_; i++) {
                free_small_slab_nums.push_back(0);
            }
            free_large_slab_set.clear();
            release_amou.store(0);
        }
    ~PageHeap() {
        // pthread_spin_destroy(&pageheap_lock);
        delete mmapped_area_;
        for (auto mr : mrs) {
            ibv_dereg_mr(mr);
        }
    }
    DISALLOW_COPY_AND_MOVE(PageHeap);

    void print_breakdown() {
        #if (BREAKDOWN_RELEASE_SLAB)
            pthread_spin_lock(&pageheap_lock);
            common::info("Batch alloc slab failed times: %ld", batch_alloc_slab_failed_times);
            common::info("Batch alloc slab success times: %ld", batch_alloc_slab_success_times);
            pthread_spin_unlock(&pageheap_lock);
        #endif
    }

    void print_pageheap_slab_num() {
        pthread_spin_lock(&pageheap_lock);
        for (int i = 0; i < max_small_slab_pages_; i++) {
            if (free_small_slab_nums[i] != 0) {
                common::info("Free small slab num %d: %d", i, free_small_slab_nums[i]);
            }
        }
        common::info("Free large slab num: %d", free_large_slab_num);
        common::info("Free pages: %ld, Used pages: %ld", free_pages_.load(), used_pages_.load());
        pthread_spin_unlock(&pageheap_lock);
    }

    // Allocate a slab with num_pages pages.
    // If num_pages > max_small_slab_pages_, then allocate a large slab.
    // Otherwise, allocate a small slab.
    Slab *allocate_slab(uint32_t num_pages);

    // Allocate a small slab with slab_nums slabs, each slab has num_pages pages.
    // Return slab array of the small slabs.
    void batch_allocate_small_slabs(uint32_t slab_nums, uint32_t num_pages, uint32_t *got, Slab **slabs);
    void release_slab(Slab *slab);

    // Check the integrity of the pagemap.
    // Used for testing.
    bool check_pagemap_integrity();

    // Get the capacity of the page heap.
    uint64_t get_capacity() {
        return max_pages_usage_ * mm::page_size_;
    }

    int get_node_id() {
        return node_id_;
    }

    PageHeapStat get_pageheap_stat() {
        pthread_spin_lock(&pageheap_lock);
        PageHeapStat stat;
        stat.free_pages = free_pages_;
        stat.used_pages = used_pages_.load();
        stat.mmapped_pages = mmapped_pages_;
        stat.max_pages_usage = max_pages_usage_;
        stat.allocate_amount = alloc_amou.load();
        stat.released_amout = release_amou.load();
        pthread_spin_unlock(&pageheap_lock);
        return stat;
    }

    inline uint64_t get_free_page_num() {
        return free_pages_.load();
    }

    double get_used_page_ratio() {
        auto u = used_pages_.load();
        double r = static_cast<double>(u) / static_cast<double>(max_pages_usage_);
        return r;
    }

private:
    // Page size is defined by SAFE, not by system-defined 4KB page
    const uint32_t max_small_slab_pages_; // 128 default
    const uint64_t least_mmap_pages_; // 2MB hugepage default
    const uint64_t max_pages_usage_;
    const int node_id_; // -1 for local node, >= 0 for remote node
    bool local_only; // Only used for local node
    std::vector<ibv_mr *> mrs; // Empty for remote node, mrs is stored in remote runtime

    std::vector<common::LinkedList<Slab *>> free_small_slab_lists;
    std::vector<int> free_small_slab_nums;
    std::atomic<uint64_t> free_pages_; // pages available for slab allocation
    std::atomic<uint64_t> used_pages_;
    std::atomic<uint64_t> release_amou;
    std::atomic<uint64_t> alloc_amou;

    uint64_t mmapped_pages_; // pages mmapped from system
    std::set<Slab *, SlabComparatorWithSize> free_large_slab_set;
    int free_large_slab_num;

    std::unordered_map<Slab *, int> debug_slab_map;

    // Same as TCMalloc, PageHeap uses a global spinlock to protect the data structures
    pthread_spinlock_t pageheap_lock;

    // Defined in Carbink Paper.
    const uint32_t first_level_bit = 20;
    const uint32_t second_level_bit = 15;
    // const uint32_t search_mem_limit_for_merge = 2 * 1024 * 1024; // 2MB
    const uint32_t search_mem_limit_for_merge = 256 * 1024;
    PageMap pagemap; // read without lock, write requires lock

    // Record the mmaped area.
    std::unordered_map<uint64_t, uint64_t>* mmapped_area_;

    // Allocate_large_slab not smaller than num_pages from large_slab_set
    // If no available slab, then request system
    // If system hugepages used up, then return nullptr
    Slab *allocate_large_slab(uint32_t num_pages);

    // Find slab not smaller than num_pages.
    Slab *find_free_small_slab(uint32_t num_pages);

    // Merge adjacent slabs.
    // Return the merged slab.
    Slab *merge_adjacent_slabs(Slab *slab);

    Slab *try_merge_left_slab(Slab *slab);
    Slab *try_merge_right_slab(Slab *slab);

    // Split slab into splits_num slabs with num_pages, and put back rest slabs.
    // Return the slab array of the splits.
    // slab will be deleted, and set to nullptr.
    void split_slab(Slab **slab, uint32_t num_pages, Slab **splits, uint32_t splits_num);

    void stat_check(); // for debug
};

} // namespace mm

#endif // PAGEHEAP_HH