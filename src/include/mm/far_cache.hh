#ifndef FAR_CACHE_HH
#define FAR_CACHE_HH

#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/macros.hh"
#include "common/normal_list.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "mm/remote_slabs_list.hh"
#include "mm/slab.hh"
#include "mm/thread_slab_cache.hh"
#include "mm/mm.hh"
#include "swap/ec_stripe.hh"
#include <cstdint>
#include <cstdio>
#include <pthread.h>
#include <unordered_map>
#include <vector>

namespace mm {

struct RemoteObjectSlot {
    uint64_t ptr;
    Slab *slab = nullptr;
    uint64_t slab_id;
    uint32_t slot_idx;
};

struct ObjectAllocSlab {
    Slab *slab;
    uint64_t slab_id; // remote slab id
    uint32_t next_idx; // next allocated slot index
};

// Thread safe slab cache for remote pageheap
class FarCache {
public:
    FarCache() = delete;
    FarCache(uint32_t size_class_num, PageHeap *pageheap,
                    // uint64_t max_cache_size_per_size_class = 256 * KiB)
                    uint64_t max_cache_size_per_size_class = 1 * MiB, int async_swap_out_ = 0, std::function<void(int)> wait_all_evicting_reqs_complete_ = nullptr)
                    : size_class_num_(size_class_num),
                      ordered_slab_lists_(size_class_num),
                      batch_size_(size_class_num),
                      pageheap_(pageheap)
    {
        for (uint32_t i = 0; i < size_class_num; i++) {
            batch_size_[i] = 1;
        }

        for (uint32_t i = 0; i < size_class_num; i++) {
            cur_object_allocated_slabs_.push_back({nullptr, 0});
        }

        auto max_pages_num_per_size_class = max_cache_size_per_size_class / mm::page_size_;
        for (uint32_t i = 0; i < size_class_num; i++) {
            max_slab_num_per_size_class_.push_back(max_pages_num_per_size_class / size_map.class_to_pages(i));
        }
        async_swap_out = async_swap_out_;
        wait_all_evicting_reqs_complete = wait_all_evicting_reqs_complete_;
    }
    ~FarCache() {
        // Not implemented yet
    }

    DISALLOW_COPY_AND_MOVE(FarCache);

    Slab *allocate_slab(uint32_t size_class) {
        // if free slabs in cache empty, allocate from pageheap
        if (ordered_slab_lists_[size_class].empty()) {
            if (async_swap_out) {
                wait_all_evicting_reqs_complete(size_class);
            }
            // Batch allocate slabs from pageheap
            if (batch_size_[size_class] < max_slab_num_per_size_class_[size_class]) {
                batch_size_[size_class]++;
            }
            // Batch allocate new slabs from pageheap
            uint32_t got = 0;
            uint32_t slab_need = batch_size_[size_class];
            Slab *slabs[slab_need];
            memset(slabs, 0, sizeof(Slab*) * slab_need);

            pageheap_->batch_allocate_small_slabs(slab_need, mm::size_map.class_to_pages(size_class), &got, slabs);
            if (got == 0) {
                return nullptr;
            }
            for (uint32_t i = 0; i < got - 1; i++) {
                slabs[i]->set_size_class(size_class);
                ordered_slab_lists_[size_class].push_back(slabs[i]);
            }
            auto ret_slab = slabs[got - 1];
            ret_slab->set_size_class(size_class);
            return ret_slab;
        }

        // pop slab from the list
        auto slab = ordered_slab_lists_[size_class].pop_front();
        return slab;
    }

    RemoteObjectSlot allocate_object_with_rkey(uint32_t size_class) {
        auto slab = cur_object_allocated_slabs_[size_class].slab;
        auto next_idx = cur_object_allocated_slabs_[size_class].next_idx;
        auto object_num_per_slab = mm::size_map.get_object_num_per_slab(size_class);
        if (slab == nullptr || next_idx >= object_num_per_slab) {
            auto slab_new = allocate_slab(size_class);
            if (slab_new == nullptr) {
                return {0, nullptr, 0, 0};
            }
            DEBUG_ASSERT(slab_new->get_stat() == mm::SlabStatus::THREAD_LOCAL, "Slab status should be THREAD_LOCAL");
            cur_object_allocated_slabs_[size_class].slab = slab = slab_new;
            cur_object_allocated_slabs_[size_class].next_idx = next_idx = 0;
            // Allocate a remote_slab_id for the slab
            auto new_remote_slab_id = get_new_remote_slab_id();
            add_slab_to_map(new_remote_slab_id, slab_new);
            cur_object_allocated_slabs_[size_class].slab_id = new_remote_slab_id;
        }

        DEBUG_ASSERT(slab, "Slab is null");
        // Get start address of the slab
        auto slab_start_addr = reinterpret_cast<uint64_t>(slab->get_start_addr());
        // Get the object address
        auto object_addr = slab_start_addr + next_idx * mm::size_map.class_to_size(size_class);
        auto slot_idx = next_idx;
        // Debugging
        {
            DEBUG_ASSERT(slot_idx != object_num_per_slab, "Slab index should not be equal to object num per slab");
        }
        // Mark the slot as used
        // Assert that the slot is not marked yet
        DEBUG_ASSERT(slab->test_slot(next_idx) == false, "Slot should not be marked yet");
        slab->mark_slot(next_idx);
        // Update the next index
        cur_object_allocated_slabs_[size_class].next_idx++;
        if (slot_idx == object_num_per_slab - 1) {
            DEBUG_ASSERT(cur_object_allocated_slabs_[size_class].next_idx == object_num_per_slab, "Next index should be equal to object num per slab");
            // Old slab need to be managed
            auto node_id = slab->get_node_id();
            if (node_id >= ec::ec_k) {
                slab->set_stat(SlabStatus::PARITY);
                // Parity slabs are not inserted to remote slab lists
            } else {
                slab->set_stat(SlabStatus::REMOTE, cur_object_allocated_slabs_[size_class].slab_id);
                // remote_slabs_manager->insert_slab(slab);
            }
        }
        // Get the remote key
        auto rkey = cur_object_allocated_slabs_[size_class].slab->rkey;
        // Return the object address and remote key
        return {object_addr, slab, cur_object_allocated_slabs_[size_class].slab_id, slot_idx};
    }

private:

    // small slab lists
    const uint32_t size_class_num_;
    std::vector<common::LinkedList<Slab*>> ordered_slab_lists_;
    std::vector<ObjectAllocSlab> cur_object_allocated_slabs_; // Object will be allocated from this slab
    std::vector<uint32_t> batch_size_;
    std::vector<int> max_slab_num_per_size_class_;
    PageHeap *pageheap_;
    // If aync swap out is enabled
    // Need to wait all async swap out complete before allocate a new slab
    int async_swap_out;
    // Funtion for waiting all async swap out complete
    std::function<void(int)> wait_all_evicting_reqs_complete;

};

} // namespace mm

#endif // SLABCACHE_HH