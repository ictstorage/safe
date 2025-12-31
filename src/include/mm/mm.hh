#ifndef MM_HH
#define MM_HH

#include "common/concurrent_map.hh"
#include "common/debug_info.hh"
#include "mm/global_slab_cache.hh"
#include "mm/pageheap.hh"
#include "mm/rm_cmpc.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include "mm/thread_slab_cache.hh"
#include "swap/ec_stripe.hh"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <pthread.h>
#include <sys/types.h>
#include <vector>

#define BREAKDOWN_EXP 0

namespace mm {

#define THRESHOLD 0.92

extern PageHeap *l_pageheap;
extern std::vector<PageHeap *> r_pageheaps;
extern thread_local ThreadSlabCache *l_thread_slab_cache;
extern std::atomic<uint64_t> debug_evict_used;
extern std::atomic<uint64_t> debug_rma_used;
extern std::atomic<uint64_t> debug_lock_time;
extern std::atomic<uint64_t> debug_total;
extern std::atomic<uint64_t> debug_defrag;
extern std::atomic<uint64_t> debug_loop;
extern std::atomic<uint64_t> debug_find_mergable_time;
extern std::atomic<uint64_t> debug_merge_time;
extern std::atomic<uint64_t> debug_release;
extern std::atomic<uint64_t> debug_merge_defrag;
extern std::atomic<uint64_t> merge_read;
extern std::atomic<uint64_t> merge_cpy;
extern std::atomic<uint64_t> merge_write;
extern std::atomic<uint64_t> merge_update;
extern std::atomic<uint64_t> merge_release;
extern std::atomic<uint64_t> merge_add;
extern bool default_release;
extern int if_test_gc_prob;

enum CodingMethod {
    CROSS_CODING = 0,
    SELF_CODING = 1,
    SELF_CODING_ASYNC = 2,
    CROSS_CODING_ASYNC = 3,
    NON_FT = 4,
    REP3 = 5,
};

uint64_t debug_get_evict_alloc_num();
uint64_t debug_get_evict_slab_num();
uint64_t debug_get_evict_release_slab_num();
uint64_t debug_get_remove_slab_num();
uint64_t get_evict_amount();
uint64_t get_evict_time();
CodingMethod coding_method(int size_class);

// Add new slab to slabid_to_slab_map
void add_slab_to_map(uint64_t slab_id, Slab *slab);
// Find slab by slab_id and remove it from slabid_to_slab_map
Slab *find_slab_and_remove(uint64_t slab_id);
Slab *find_slab(uint64_t slab_id);
void init_slab_map();
uint64_t get_new_remote_slab_id();

inline void report_memory_statistics() {
    auto _l = l_pageheap->get_pageheap_stat();
    auto l_mmaped = _l.mmapped_pages;
    auto l_used = _l.used_pages;
    auto l_available = _l.max_pages_usage - _l.used_pages;
    uint64_t r_mmaped = 0;
    std::vector<int> r_used_ratio;
    uint64_t parity_pages_num_ = 0;
    uint64_t data_pages_num_ = 0;
    uint64_t alloced = 0, released = 0;
    for (auto &pageheap : r_pageheaps) {
        auto _r = pageheap->get_pageheap_stat();
        r_mmaped += _r.mmapped_pages;
        auto ratio_ = static_cast<double>(_r.used_pages) / static_cast<double>(_r.max_pages_usage);
        r_used_ratio.push_back(ratio_ * 100);
        if (pageheap->get_node_id() >= ec::ec_k) {
            parity_pages_num_ += _r.used_pages;
        } else {
            data_pages_num_ += _r.used_pages;
        }
        alloced += _r.allocate_amount;
        released += _r.released_amout;
    }

    auto l_stat = l_pageheap->get_pageheap_stat();
    auto l_release_pages_num = l_stat.released_amout;

    auto g_stat = global_slab_cache.report_statistics();
    auto hot = g_stat.hot_slabs_count;
    auto cold = g_stat.cold_slabs_count;
    auto unfiltered = g_stat.unfiltered_slabs_count;
    auto other = g_stat.other_slabs_count;

    common::info("==================================================================");
    auto compacted = get_remote_memory_compaction_amount();
    if (compacted > 0) {
        common::info("Remote memory compaction amount: %ld", compacted);
    }
    common::info("Local mmaped pages: %ld, used pages: %ld, available pages: %ld", l_mmaped, l_used, l_available);
    common::info("Remote mmaped pages: %ld, data pages: %ld, parity_pages %ld", r_mmaped, data_pages_num_, parity_pages_num_);
    printf("\tRemote used ratio: [");
    for (size_t i = 0; i < r_pageheaps.size(); i++) {
        printf("%d%% ", r_used_ratio[i]);
    }
    printf("]\n");
    common::info("Local Ratio: %f", (double)(l_used) / (l_used + data_pages_num_));
    common::info("Hot: %ld, Local Cold: %ld, Unfiltered: %ld, Other: %ld", hot, cold, unfiltered, other);
    common::info("Hot/Cold: %f", (double)(hot + other + unfiltered) / (cold + data_pages_num_));
    // for debug
    // common::info("Stripes page amout : %lu", ec::debug_stripe_data_amout.load());
    // common::info("Alloc : %d, Release: %d", alloced, released);
    // common::info("[RM_CMPT]GC: %lu", debug_get_remote_memory_gc());
    // common::info("[EVICT]Alloc: %lu", debug_get_evict_alloc_num());
    // common::info("[STRIPE]Add stripe page amount : %lu, remove %lu", ec::get_add_stripe_amount(), ec::get_remove_stripe_amount());
    // common::info("Remove: %lu, Evict: %lu, Release: %lu", debug_get_remove_slab_num(), debug_get_evict_slab_num(), debug_get_evict_release_slab_num());
    // common::info("Released in PH %lu", l_release_pages_num);
    // common::info("%lu", cpu_time.load());
    common::info("BW Evict: %lu, GC %lu", debug_evict_used.load() / 1024 / 1024 / 1024, debug_rma_used.load() / 1024 / 1024 / 1024);
    common::info("Defrag: %lu, Loop: %lu, Lock: %lu, Find mergable: %lu, Merge: %lu", 
        debug_defrag.load() / 1000 / 1000 / 1000, debug_loop.load() / 1000 / 1000 / 1000,
        debug_lock_time.load() / 1000 / 1000 / 1000,
        debug_find_mergable_time.load() / 1000 / 1000 / 1000, debug_merge_time.load() / 1000 / 1000 / 1000);
    auto r__ = merge_read.load(); auto c__ = merge_cpy.load();
    auto w__ = merge_write.load(); auto u__ = merge_update.load();
    auto rl__ = merge_release.load(); auto a__ = merge_add.load();
    auto total = r__ + w__ + c__ + u__ + rl__ + a__;
    common::info("Directly release: %lu, Merge/Defrag release: %lu", debug_release.load() / 1000 / 1000 / 1000, debug_merge_defrag.load() / 1000 / 1000 / 1000);
    common::info("Read: %f, Cpy: %f, Write: %f, Update: %f, Release: %f, Add: %f",
        (double)r__ / total, (double)c__ / total, (double)w__ / total, (double)u__ / total, (double)rl__ / total, (double)a__ / total);
    common::info("==================================================================");
}

static inline void statistics_remote_usage_lists() {
    common::info("==================================================================");
    common::info("==================================================================");
    uint64_t total_data_amount = 0;
    uint64_t total_parity_amount = 0;
    uint64_t total_holes_amount = 0;
    uint64_t total_frag_amount = 0;
    uint64_t total_unreleased_amount = 0;
    uint64_t total_pages_num = 0;
    uint64_t total_stripe_metadata = 0;

    std::vector<uint64_t> size_class_frag_amout;
    for (int i = 0; i < size_map.get_size_class_num(); i++) {
        uint64_t stripe_metadata_amount_ = 0;
        uint64_t data_amount_ = 0;
        uint64_t holes_amount_ = 0;
        uint64_t frag_amount_ = 0;
        uint64_t unreleased_amount_ = 0;
        uint64_t parity_amount_ = 0;
        uint64_t page_num = 0;
        // Judge if this size class is self-coding
        auto code = coding_method(i);
        if (code == CodingMethod::REP3) {
            return;
        }
        if (code == CodingMethod::SELF_CODING || code == CodingMethod::SELF_CODING_ASYNC) {
            auto split_size_class = mm::size_map.get_size_class(mm::size_map.class_to_size(i) / ec::ec_k);
            ec::slab_stripe_lists_sc_->statistics_stripe_holes(split_size_class, &stripe_metadata_amount_, &data_amount_, &holes_amount_, &frag_amount_, &unreleased_amount_, &parity_amount_, &page_num);
        } else {
            ec::slab_stripe_lists_cc_->statistics_stripe_holes(i, &stripe_metadata_amount_, &data_amount_, &holes_amount_, &frag_amount_, &unreleased_amount_, &parity_amount_, &page_num);
        }
        // size_class_amout.push_back(data_amount_ + holes_amount_ + frag_amount_ + unreleased_amount_);
        size_class_frag_amout.push_back(holes_amount_ + frag_amount_);
        if (data_amount_ == 0 && holes_amount_ == 0 && frag_amount_ == 0 && unreleased_amount_ == 0) {
            continue; // Skip empty size classes
        }
        if (code == CodingMethod::NON_FT) {
            holes_amount_ = 0;
            parity_amount_ = 0;
        }
        // common::info("Object size: %lu, Slab size: %lu, Data ratio: %f, Parity ratio: %f, Holes ratio: %f, Frag ratio: %f, Unreleased ratio: %f",
        //             size_map.class_to_size(i), size_map.class_to_pages(i) * page_size_,
        //             (double)data_amount_ / (data_amount_ + holes_amount_ + frag_amount_ + parity_amount_ + unreleased_amount_),
        //             (double)parity_amount_ / (data_amount_ + holes_amount_ + frag_amount_ + parity_amount_ + unreleased_amount_),
        //             (double)holes_amount_ / (data_amount_ + holes_amount_ + frag_amount_ + parity_amount_ + unreleased_amount_),
        //             (double)frag_amount_ / (data_amount_ + holes_amount_ + frag_amount_ + parity_amount_ + unreleased_amount_),
        //             (double)unreleased_amount_ / (data_amount_ + holes_amount_ + frag_amount_ + parity_amount_ + unreleased_amount_));
        // common::info("SC: %d, Data Amount: %lu, Holes Amount: %lu, Frag Amount: %lu, Unreleased Amount: %lu, Parity Amount: %lu",
                    // i, data_amount_, holes_amount_, frag_amount_, unreleased_amount_, parity_amount_);
        total_data_amount += data_amount_;
        total_parity_amount += parity_amount_;
        total_holes_amount += holes_amount_;
        total_frag_amount += frag_amount_;
        total_unreleased_amount += unreleased_amount_;
        total_pages_num += page_num;
        total_stripe_metadata += stripe_metadata_amount_;
    }
    for (int i = 0; i < size_class_frag_amout.size(); i ++) {
        auto s__ = size_class_frag_amout[i];
        if (s__ != 0) {
            // common::info("%d, %f", size_map.class_to_size(i), (double)s__ / (total_data_amount + total_holes_amount + total_unreleased_amount + total_parity_amount));
            common::info("%d, %f", size_map.class_to_size(i), (double)s__ / (total_data_amount + total_holes_amount + total_parity_amount));
        }
    }
    // common::info("Page Num %lu", total_pages_num);
    common::info("Total Data Amount: %lu, Total Holes Amount: %lu, Total Frag Amount: %lu, Total Unreleased Amount: %lu, Total Parity Amount: %lu",
                total_data_amount, total_holes_amount, total_frag_amount, total_unreleased_amount, total_parity_amount);
    common::info("[Usage] Data: %lu, Parity: %lu, Frag: %lu, Total: %lu", total_data_amount, total_parity_amount, total_frag_amount + total_holes_amount, total_data_amount + total_frag_amount + total_holes_amount + total_parity_amount);
    // Ratio of total data, holes, frag, unreleased and parity
    common::info("Total Data Ratio: %f, Total Parity Ratio: %f, Total Holes Ratio: %f, Total Frag Ratio: %f",
                (double)total_data_amount / (total_data_amount + total_holes_amount + total_frag_amount + total_parity_amount),
                (double)total_parity_amount / (total_data_amount + total_holes_amount + total_frag_amount + total_parity_amount),
                (double)total_holes_amount / (total_data_amount + total_holes_amount + total_frag_amount + total_parity_amount),
                (double)total_frag_amount / (total_data_amount + total_holes_amount + total_frag_amount + total_parity_amount));
    common::info("Total stripe metadata: %f", (double)total_stripe_metadata / (total_data_amount + total_holes_amount + total_frag_amount + total_parity_amount));
    common::info("==================================================================");
}

} // namespace mm

#endif // MM_HH