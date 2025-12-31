#include "mm/thread_slab_cache.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/global_slab_cache.hh"
#include "mm/page.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include <cstdint>
#include <cstring>
#include <iostream>

namespace mm {

double alloc_threshold = 0.98;

Object ThreadSlabCache::allocate_object_locally(uint32_t size_class) {
    DEBUG_ASSERT(last_positions_[size_class].last_slab != nullptr, "No available slab");
    DEBUG_ASSERT(last_positions_[size_class].slot_idx != mm::size_map.get_object_num_per_slab(size_class) - 1
            || last_positions_[size_class].last_slab->get_next() != nullptr, "No available slot");

    void* ptr = nullptr;
    Slab *used_slab = nullptr;
    auto slot_idx = last_positions_[size_class].slot_idx + 1;
    if (slot_idx == mm::size_map.get_object_num_per_slab(size_class)) {
        // The slab is full, try next slab
        auto next_slab_listnode = last_positions_[size_class].last_slab->get_next();
        ptr = reinterpret_cast<void*>(reinterpret_cast<uint64_t>(next_slab_listnode->get_data()->get_start_addr()));
        last_positions_[size_class] = {next_slab_listnode, 0};
        used_slab = next_slab_listnode->get_data();
    } else {
        auto slab = last_positions_[size_class].last_slab->get_data();
        ptr = reinterpret_cast<void*>(reinterpret_cast<uint64_t>(slab->get_start_addr()) + slot_idx * mm::size_map.class_to_size(size_class));
        last_positions_[size_class].slot_idx = slot_idx;
        used_slab = slab;
    }
    // Update slab metadata
    auto slab = last_positions_[size_class].last_slab->get_data();
    slab->mark_slot(last_positions_[size_class].slot_idx);
    return {ptr, slab->lkey};
}

void *ThreadSlabCache::allocate_object_from_local(uint32_t size_class) {
    // If no available slot, return nullptr
    if(last_positions_[size_class].last_slab == nullptr
        || (last_positions_[size_class].slot_idx == mm::size_map.get_object_num_per_slab(size_class) - 1
            && last_positions_[size_class].last_slab->get_next() == nullptr)) {
        return nullptr;
    }

    return allocate_object_locally(size_class).ptr;
}

void *ThreadSlabCache::allocate_object(uint32_t size_class) {
    return allocate_object_with_lkey(size_class).ptr;
}

Object ThreadSlabCache::allocate_object_with_lkey(uint32_t size_class, breakdown_memory_alloc *breakdown) {
    if (breakdown != nullptr) {
        breakdown->start_alloc = std::chrono::high_resolution_clock::now();
    }
    // If no available slot, allocate new slabs from pageheap
    if (last_positions_[size_class].last_slab == nullptr
        || (last_positions_[size_class].slot_idx == mm::size_map.get_object_num_per_slab(size_class) - 1
            && last_positions_[size_class].last_slab->get_next() == nullptr)) {
        // Batch allocate new slabs from pageheap
        // 1. Put all slabs in ordered_slab_lists_[size_class] to global free list
        // 2. Batch allocate new slabs from pageheap
        // 3. Update last_positions_[size_class]

        // 1. Put all slabs in ordered_slab_lists_[size_class] to global free list
        if (!ordered_slab_lists_[size_class].empty()) {
            auto debug_head = ordered_slab_lists_[size_class].get_head()->get_data();
            auto debug_content = *(uint64_t *)(debug_head->get_start_addr());
            if (!debug_content) {
                // common::error("Bug: %lx, 0", debug_head->get_start_addr());
                // DEBUG_ASSERT(debug_content, "Should not be 0");
            }
        }
        global_slab_cache.push_back_slabs(ordered_slab_lists_[size_class]);
        DEBUG_ASSERT(ordered_slab_lists_[size_class].empty(), "ordered_slab_lists_ is not empty");

        // Update batch_size_ with slow_start
        if (batch_size_[size_class] < max_slab_num_per_size_class_[size_class]) {
            batch_size_[size_class] ++;
        }
        // batch_end_time_[size_class] = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        // if (slab_nums_[size_class] != 0) {
        //     auto slab_used_up_time = (batch_end_time_[size_class] - batch_start_time_[size_class]) / slab_nums_[size_class];
        //     if (prev_slab_used_up_time_[size_class] != 0) {
        //         if (slab_used_up_time > prev_slab_used_up_time_[size_class] * 100) {
        //             if (batch_size_[size_class] > 1) {
        //                 batch_size_[size_class] /= 2;
        //             }
        //         } else {
        //             if (batch_size_[size_class] < max_slab_num_per_size_class_[size_class]) {
        //                 batch_size_[size_class] ++;
        //                 common::info("Batch size increase to %d", batch_size_[size_class]);
        //             }
        //         }
        //     }
        //     if (slab_used_up_time > 0) {
        //         prev_slab_used_up_time_[size_class] = slab_used_up_time;
        //     } else {
        //         DEBUG_PANIC("slab_used_up_time is 0");
        //     }
        // }

        slab_nums_[size_class] = 0;
        last_positions_[size_class] = {nullptr, 0xFFFFFFFFULL};

        // 2. Batch allocate new slabs from pageheap
        uint32_t got = 0;
        uint32_t slab_need = batch_size_[size_class] - slab_nums_[size_class]; Slab *slabs[slab_need];
        std::chrono::time_point<std::chrono::high_resolution_clock> start_wait;
        memset(slabs, 0, sizeof(Slab*) * slab_need);
        start_wait = std::chrono::high_resolution_clock::now();
        while (got == 0) {
            if (safe::pointer_exit_flag) {
                // Exit thread
                pthread_exit(nullptr);
            }
            // If got == 0, we will wait and retry
            if (breakdown != nullptr) {
                breakdown->wait_time = 0;
            }
            if (pageheap_->get_node_id() == -1) {
                // Wait for memory usage drop to 0.99 below
                auto ratio = pageheap_->get_used_page_ratio();
                while (ratio > alloc_threshold) {
                    ratio = pageheap_->get_used_page_ratio();
                    auto cur = std::chrono::high_resolution_clock::now();
                    // if (std::chrono::duration_cast<std::chrono::seconds>(cur - start_wait).count() > 10) {
                    //     common::error("Wait too long for memory usage drop, current ratio: %f", ratio);
                    //     DEBUG_PANIC("Wait too long for memory usage drop");
                    // }
                }
            }
            if (breakdown != nullptr) {
                auto end_wait = std::chrono::high_resolution_clock::now();
                breakdown->wait_time += std::chrono::duration_cast<std::chrono::nanoseconds>(end_wait - start_wait).count();
            }
            pageheap_->batch_allocate_small_slabs(slab_need, mm::size_map.class_to_pages(size_class), &got, slabs);
        }

        for (uint32_t i = 0; i < got; i++) {
            slabs[i]->set_size_class(size_class);
            ordered_slab_lists_[size_class].push_back(slabs[i]);
            memset(slabs[i]->get_start_addr(), 0, slabs[i]->get_num_pages() * page_size_);
            // common::info("Add slab %lx", slabs[i]->get_start_addr());
        }

        // 3. Update last_positions_[size_class]
        last_positions_[size_class] = {ordered_slab_lists_[size_class].get_head(), (uint32_t)-1};
        batch_start_time_[size_class] = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }

    auto ret = allocate_object_locally(size_class);
    if (breakdown != nullptr) {
        breakdown->end_alloc = std::chrono::high_resolution_clock::now();
    }
    return ret;
}

Slab *ThreadSlabCache::allocate_slab_from_pageheap(uint32_t size_class, breakdown_memory_alloc *breakdown) {
    // Add all slabs in ordered_slab_lists_[size_class] to global free list
    global_slab_cache.push_back_slabs(ordered_slab_lists_[size_class]);

    slab_nums_[size_class] = 0;
    last_positions_[size_class] = {nullptr, 0xFFFFFFFFULL};

    if (batch_size_[size_class] < max_slab_num_per_size_class_[size_class]) {
        batch_size_[size_class] ++;
    }

    // Batch allocate new slabs from pageheap
    uint32_t got = 0;
    uint32_t slab_need = batch_size_[size_class] - slab_nums_[size_class];
    Slab *slabs[slab_need];
    memset(slabs, 0, sizeof(Slab*) * slab_need);
    auto wait_count = 0;
    std::chrono::time_point<std::chrono::high_resolution_clock> start_wait;
    std::chrono::time_point<std::chrono::high_resolution_clock> end_wait;
    if (breakdown != nullptr) {
        start_wait = std::chrono::high_resolution_clock::now();
    }
    if (pageheap_->get_node_id() == -1) {
        // Wait for memory usage drop to 0.99 below
        auto ratio = pageheap_->get_used_page_ratio();
        while (ratio > alloc_threshold) {
            wait_count++;
            ratio = pageheap_->get_used_page_ratio();
        }
    }
    if (breakdown != nullptr) {
        auto end_wait = std::chrono::high_resolution_clock::now();
        breakdown->wait_time = std::chrono::duration_cast<std::chrono::nanoseconds>(end_wait - start_wait).count();
    }
    pageheap_->batch_allocate_small_slabs(slab_need, mm::size_map.class_to_pages(size_class), &got, slabs);
    if (got == 0) {
        return nullptr;
    }

    for (uint32_t i = 0; i < got - 1; i++) {
        slabs[i]->set_size_class(size_class);
        ordered_slab_lists_[size_class].push_back(slabs[i]);
    }

    // Update last_positions_[size_class]
    last_positions_[size_class] = {ordered_slab_lists_[size_class].get_head(), (uint32_t)-1};
    if (got == 1) {
        // If only one slab, set last_slab to nullptr
        DEBUG_ASSERT(last_positions_[size_class].last_slab == nullptr, "last_slab should be nullptr");
    }

    auto ret_slab = slabs[got - 1];
    ret_slab->set_size_class(size_class);

    if (breakdown != nullptr) {
        breakdown->end_alloc = std::chrono::high_resolution_clock::now();
    }
    return ret_slab;
}

Slab *ThreadSlabCache::allocate_slab(uint32_t size_class, breakdown_memory_alloc *breakdown) {
    if (breakdown != nullptr) {
        breakdown->start_alloc = std::chrono::high_resolution_clock::now();
    }

    if (last_positions_[size_class].last_slab == nullptr) {
        return allocate_slab_from_pageheap(size_class, breakdown);
    }

    // If current slab not used yet, return it
    if (last_positions_[size_class].slot_idx == 0xFFFFFFFFULL || last_positions_[size_class].slot_idx == -1) {
        auto slab = last_positions_[size_class].last_slab->get_data();
        last_positions_[size_class].last_slab = last_positions_[size_class].last_slab->get_next();
        ordered_slab_lists_[size_class].find_and_remove(slab);
        last_positions_[size_class].slot_idx = -1;
        if (breakdown != nullptr) {
            breakdown->wait_time = 0;
            breakdown->end_alloc = std::chrono::high_resolution_clock::now();
        }
        return slab;
    }

    // If next slab exists, return it
    auto next_slab_listnode = last_positions_[size_class].last_slab->get_next();
    if (next_slab_listnode != nullptr) {
        // Remove the slab from ordered_slab_lists_
        auto slab = next_slab_listnode->get_data();
        ordered_slab_lists_[size_class].find_and_remove(slab);
        if (breakdown != nullptr) {
            breakdown->wait_time = 0;
            breakdown->end_alloc = std::chrono::high_resolution_clock::now();
        }
        return slab;
    }

    // If no next slab, allocate a new slab from pageheap
    return allocate_slab_from_pageheap(size_class, breakdown);
}

// If you need to free an object, you should call ~RemotablePointer() to free the object
// This function is used for rollback thread local object allocation
void ThreadSlabCache::deallocate_object(uint32_t size_class, void *ptr) {
    // Get slab and slot index
    auto slab = last_positions_[size_class].last_slab->get_data();
    auto slot_idx = last_positions_[size_class].slot_idx;
    DEBUG_ASSERT(slab->test_slot(slot_idx), "Slot is not marked");

    // Clear slot
    slab->clear_slot(slot_idx);
    // Rollback last_positions to last last position
    if (slot_idx == 0) {
        auto prev_slab_listnode = last_positions_[size_class].last_slab->get_prev();
        if (prev_slab_listnode != nullptr) {
            last_positions_[size_class] = {prev_slab_listnode, static_cast<uint32_t>(mm::size_map.get_object_num_per_slab(size_class) - 1)};
        } else {
            // The first slot, back to the initial state
            last_positions_[size_class].last_slab = nullptr;
            last_positions_[size_class].slot_idx = 0xFFFFFFFFULL;
        }
    } else {
        last_positions_[size_class].slot_idx = slot_idx - 1;
    }

    return;
}


thread_local ThreadSlabCache *l_thread_slab_cache = nullptr;

} // namespace mm