/*
 * Test stripe compact logic in local mm
 * Allocator threads allocate new stripes and insert them to stripe list
 * Swap threads swap slab in stripes
 * Compact threads compact stripes
 */

#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/far_cache.hh"
#include "mm/pageheap.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include "swap/ec_stripe.hh"
#include "mm/rm_cmpc.hh"
#include <atomic>
#include <pthread.h>
#include <thread>
#include <unistd.h>
#include <vector>

#define ALLOCER_NUM 10
#define SWAPPER_NUM 20
#define COMPACTER_NUM 4
#define LIST_NUM 32

mm::PageHeap *phs[ec::ec_m];
volatile int exit_flag = 0;
struct TestSlab {
    mm::Slab *slab;
    int swap_count = 0;
    int node_id = -1; // Node ID of the slab, -1 means local node
};
struct TestSlabList {
    TestSlabList() {
        pthread_spin_init(&lock, PTHREAD_PROCESS_PRIVATE);
    }
    ~TestSlabList() {
        pthread_spin_destroy(&lock);
    }
    common::LinkedList<TestSlab> remote_slab_lists;
    pthread_spinlock_t lock;
};
std::vector<TestSlabList> slabs_list(LIST_NUM);

void alloc_thread(int td_n) {
    mm::Slab *slabs[ec::ec_m];
    mm::FarCache *far_cache[ec::ec_m];
    for (int i = 0; i < ec::ec_m; ++i) {
        far_cache[i] = new mm::FarCache(mm::size_map.get_size_class_num(), phs[i]);
        if (!far_cache[i]) {
            common::error("FarCache initialization failed for thread %d", i);
            return;
        }
    }

    while (!exit_flag) {
        // Allocate slabs for each thread
        int size_class =  10 + rand() % 20; // Random size class between 29 and 48
        int slot_num = mm::size_map.get_object_num_per_slab(size_class);
        for (int i = 0; i < ec::ec_m; ++i) {
            // slabs[i] = far_cache[i]->allocate_slab(size_class);
            if (!slabs[i]) {
                common::error("Failed to allocate slab in thread %d", td_n);
                while (slabs[i] == nullptr && !exit_flag) {
                    usleep(1000); // Sleep for a while before retrying
                    // Retry allocation if slab is null
                    // slabs[i] = far_cache[i]->allocate_slab(size_class);
                }
            }
            slabs[i]->set_node_id(i); // Set node ID for the slab
            for (int j = 0; j < slot_num; j ++) {
                slabs[i]->mark_slot(j); // Initialize the first slab's slots
            }
        }

        // Create a new stripe with allocated slabs
        auto stripe = new ec::SlabStripe(ec::ec_m, slabs);
        for (int i = 0; i < ec::ec_m; ++i) {
            DEBUG_ASSERT(slabs[i] != nullptr, "Slab should not be null");
            slabs[i]->set_stripe(reinterpret_cast<uint64_t *>(stripe));
        }

        // Insert the stripe into the stripe list
        ec::slab_stripe_lists_cc_->add_new_stripe(size_class, stripe);

        // Add slabs to the test slab list
        for (int i = 0; i < ec::ec_k; ++i) {
            int list_n = rand() % LIST_NUM;
            pthread_spin_lock(&slabs_list[list_n].lock);
            slabs_list[list_n].remote_slab_lists.push_back({slabs[i], 0, i});
            pthread_spin_unlock(&slabs_list[list_n].lock);
        }
    }
}

std::atomic<int> swap_count(0);
void swapper_thread(int td_n) {
    while (!exit_flag) {
        // Swap slabs in stripes
        int list_n = rand() % LIST_NUM;
        pthread_spin_lock(&slabs_list[list_n].lock);
        if (slabs_list[list_n].remote_slab_lists.empty()) {
            pthread_spin_unlock(&slabs_list[list_n].lock);
            continue; // No slabs to swap
        }
        auto slab = slabs_list[list_n].remote_slab_lists.pop_front();
        pthread_spin_unlock(&slabs_list[list_n].lock);
        if (!slab.slab) {
            DEBUG_PANIC("Fetch nullptr slab from slab list");
        }

        slab.slab->clear_slot(slab.swap_count);
        slab.swap_count++;
        swap_count++;
        if (swap_count % 1000000 == 0) {
            common::info("Thread %d swapped %d objects", td_n, swap_count.load());
        }
        if (slab.swap_count == mm::size_map.get_object_num_per_slab(slab.slab->get_size_class())) {
            DEBUG_ASSERT(slab.slab->is_empty(), "Slab should be empty after swapping all slots");
            auto stripe = reinterpret_cast<ec::SlabStripe *>(slab.slab->get_stripe());
            stripe->set_stripe_holes(slab.node_id);
        } else {
            // Reinsert the slab back to the list
            pthread_spin_lock(&slabs_list[list_n].lock);
            slabs_list[list_n].remote_slab_lists.push_back(slab);
            pthread_spin_unlock(&slabs_list[list_n].lock);
        }
    }
}

void compact_thread(int td_n) {
    mm::RemoteMemoryCompaction::remote_memory_compaction_execute(phs);
}

int main() {
    int max_page_usage = 38 * GiB / mm::page_size_;
    int least_mmap_pages = 1 * GiB / mm::page_size_;
    for (int i = 0; i < ec::ec_m; ++i) {
        phs[i] = new mm::PageHeap(max_page_usage, 128, least_mmap_pages, true);
        if (!phs[i]) {
            common::error("PageHeap initialization failed for thread %d", i);
            return -1;
        }
    }
    // ec::slab_stripe_lists_cc_ = std::make_unique<ec::SlabStripeeListsFineLock>(mm::size_map.get_size_class_num());

    for (int i = 0; i < ALLOCER_NUM; ++i) {
        std::thread(alloc_thread, i).detach();
    }

    for (int i = 0; i < SWAPPER_NUM; ++i) {
        std::thread(swapper_thread, i).detach();
    }

    for (int i = 0; i < COMPACTER_NUM; ++i) {
        std::thread(compact_thread, i).detach();
    }

    while (true) {}
}