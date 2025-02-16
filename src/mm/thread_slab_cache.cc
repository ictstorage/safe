#include "mm/thread_slab_cache.hh"
#include "mm/sizemap.hh"
#include <cstdint>

namespace mm {

void *ThreadSlabCache::allocate_object_locally(uint32_t size_class) {
    // If no available slot, return nullptr
    if (last_positions_[size_class].last_slab == nullptr
        || (last_positions_[size_class].slot_idx == mm::size_map.get_object_num_per_slab(size_class) - 1
            && last_positions_[size_class].last_slab->get_next() == nullptr)) {
        return nullptr;
    }

    void* ptr = nullptr;
    auto slot_idx = last_positions_[size_class].slot_idx + 1;
    if (slot_idx == mm::size_map.get_object_num_per_slab(size_class)) {
        // The slab is full, try next slab
        auto next_slab_listnode = last_positions_[size_class].last_slab->get_next();
        ptr = reinterpret_cast<void*>(reinterpret_cast<uint64_t>(next_slab_listnode->get_data()->get_start_addr()));
        last_positions_[size_class] = {next_slab_listnode, 0};
    } else {
        auto slab = last_positions_[size_class].last_slab->get_data();
        ptr = reinterpret_cast<void*>(reinterpret_cast<uint64_t>(slab->get_start_addr()) + slot_idx * mm::size_map.class_to_size(size_class));
        last_positions_[size_class].slot_idx = slot_idx;
    }

    // Update slab metadata
    auto slab = last_positions_[size_class].last_slab->get_data();
    slab->mark_slot(last_positions_[size_class].slot_idx);
    return ptr;
}

void *ThreadSlabCache::allocate_object(uint32_t size_class) {
    // If no available slot, allocate new slabs from pageheap
    if (last_positions_[size_class].last_slab == nullptr
        || (last_positions_[size_class].slot_idx == mm::size_map.get_object_num_per_slab(size_class) - 1
            && last_positions_[size_class].last_slab->get_next() == nullptr)) {
        // TODO:
        // 1. Put all slabs in ordered_slab_lists_[size_class] to global free list
        // 2. Batch allocate new slabs from pageheap
        // 3. Update last_positions_[size_class]

        // Set batch_size_ with slow_start
        // TODO: slow_start(size_class);
        if (batch_size_[size_class] < 10) {
            batch_size_[size_class] += 1;
        }

        uint32_t got = 0;
        uint32_t slab_need = batch_size_[size_class] - slab_nums_[size_class];
        Slab *slabs[slab_need];
        // Get current time
        auto start = std::chrono::high_resolution_clock::now();
        while (!got) {
            memset(slabs, 0, sizeof(Slab*) * slab_need);
            pageheap_->batch_allocate_small_slabs(slab_need, mm::size_map.class_to_pages(size_class), &got, slabs);
            // if 10ms not got, PANIC
            auto end = std::chrono::high_resolution_clock::now();
            auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
            if (duration.count() > 10) {
                DEBUG_PANIC("Allocate object failed: no available slab");
            }
        }

        for (uint32_t i = 0; i < got; i++) {
            slabs[i]->set_size_class(size_class);
            ordered_slab_lists_[size_class].push_back(slabs[i]);
        }
        // Update last_positions_[size_class]
        last_positions_[size_class] = {ordered_slab_lists_[size_class].get_head(), (uint32_t)-1};
    }

    void* ptr = nullptr;
    auto slot_idx = last_positions_[size_class].slot_idx + 1;
    if (slot_idx == mm::size_map.get_object_num_per_slab(size_class)) {
        // The slab is full, try next slab
        auto next_slab_listnode = last_positions_[size_class].last_slab->get_next();
        ptr = reinterpret_cast<void*>(reinterpret_cast<uint64_t>(next_slab_listnode->get_data()->get_start_addr()));
        last_positions_[size_class] = {next_slab_listnode, 0};
    } else {
        auto slab = last_positions_[size_class].last_slab->get_data();
        ptr = reinterpret_cast<void*>(reinterpret_cast<uint64_t>(slab->get_start_addr()) + slot_idx * mm::size_map.class_to_size(size_class));
        last_positions_[size_class].slot_idx = slot_idx;
    }

    // Update slab metadata
    auto slab = last_positions_[size_class].last_slab->get_data();
    slab->mark_slot(last_positions_[size_class].slot_idx);
    return ptr;
}

void ThreadSlabCache::deallocate_object(uint32_t size_class, void *ptr) {
    return;
}

uint32_t ThreadSlabCache::slow_start(uint32_t size_class) {
    // Create new slab, push it to ordered_slab_lists_[size_class], return slot index
    // ...existing code...
    return 0;
}

thread_local ThreadSlabCache *l_thread_slab_cache = nullptr;

} // namespace mm