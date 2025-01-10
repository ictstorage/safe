#include "mm/filtering.hh"
#include "mm/global_slab_cache.hh"
#include "mm/sizemap.hh"
#include <cstdint>
#include <cstring>
#include <sys/types.h>
#include <unistd.h>
#include <chrono>

namespace mm {

thread_local Filtering *filtering_instance = nullptr;

void Filtering::filtering_one_size_class(int size_class) {
    while (true) {
        // Pop a slab from the global slab list tail
        auto slab = global_slab_cache.pop_back_small_object_slab(size_class);
        if (slab == nullptr) {
            return;
        }
        // Check if slab with interval exceeds the threshold
        // If exceeds, start filtering every objects on the slab
        // else, filter next size class slab
        auto now = std::chrono::system_clock::now();
        auto last_filtered_time = slab->get_last_filtered_time();
        auto ival = std::chrono::duration_cast<std::chrono::microseconds>(now - last_filtered_time).count();
        if (ival <= interval_us_) {
            // Insert to the global slab list front
            global_slab_cache.insert_head_small_object_slab(size_class, slab);
            return;
        }
        //  Start filtering
        // 1. For each object in the slab, check if it is free or not
        // 2. Then check if it is hot or cold
        // 3. If hot, insert to the hot buffer
        // 4. If cold, insert to the cold buffer
        //  4.1 If buffer is full, return the slab to global slab list
        // 5. Update the last filtered time
        // 6. Return the slab to pageheap
        for (int j = 0; j < size_map.get_object_num_per_slab(size_class); j++) {
            // Check if the object is free
            // Synchronization between filtering and user threads
            // will be explained in the pointer.cc:dereference() and free() function
            if (!slab->test_slot(j)) {
                continue;
            }

            // Interact with object pointer
            bool hotness = 0;

            // Moving object to buffer
            if (hotness) {
                if (hot_buffer_next_pos_[size_class] == size_map.get_object_num_per_slab(size_class)) {
                    // Buffer is full, return slab to global slab list
                    hot_buffer_[size_class]->set_last_filtered_time(std::chrono::system_clock::now());
                    hot_buffer_[size_class]->set_stat(SlabStatus::HOT);
                    global_slab_cache.insert_head_small_object_slab(size_class, slab);
                    hot_buffer_[size_class] = l_pageheap->allocate_slab(size_map.class_to_pages(size_class));
                    hot_buffer_next_pos_[size_class] = 0;
                }
                hot_buffer_[size_class]->mark_slot(hot_buffer_next_pos_[size_class]);
                memcpy(reinterpret_cast<void*>(reinterpret_cast<uint64_t>(hot_buffer_[size_class]->get_start_addr()) + hot_buffer_next_pos_[size_class] * size_map.class_to_size(size_class)),
                       reinterpret_cast<void*>(reinterpret_cast<uint64_t>(slab->get_start_addr()) + j * size_map.class_to_size(size_class)),
                       size_map.class_to_size(size_class));
                hot_buffer_next_pos_[size_class]++;
            } else {
                if (cold_buffer_next_pos_[size_class] == size_map.get_object_num_per_slab(size_class)) {
                    // Buffer is full, return slab to global slab list
                    cold_buffer_[size_class]->set_last_filtered_time(std::chrono::system_clock::now());
                    cold_buffer_[size_class]->set_stat(SlabStatus::COLD);
                    global_slab_cache.insert_head_small_object_slab(size_class, slab);
                    cold_buffer_[size_class] = l_pageheap->allocate_slab(size_map.class_to_pages(size_class));
                    cold_buffer_next_pos_[size_class] = 0;
                }
                cold_buffer_[size_class]->mark_slot(cold_buffer_next_pos_[size_class]);
                memcpy(reinterpret_cast<void*>(reinterpret_cast<uint64_t>(cold_buffer_[size_class]->get_start_addr()) + cold_buffer_next_pos_[size_class] * size_map.class_to_size(size_class)),
                       reinterpret_cast<void*>(reinterpret_cast<uint64_t>(slab->get_start_addr()) + j * size_map.class_to_size(size_class)),
                       size_map.class_to_size(size_class));
                cold_buffer_next_pos_[size_class]++;
            }

            // Interact with object pointer
        }

        // Return slab to pageheap
        l_pageheap->release_slab(slab);
    }
}

void Filtering::filtering_execute(uint64_t interval_us) {
    filtering_instance = new Filtering(interval_us);
    // Start filtering
    while (true) {
        // Iterate all size classes from large to small
        for (int i = size_map.get_size_class_num() - 1; i >= 0; i--) {
            filtering_instance->filtering_one_size_class(i);
        }

        // Sleep for interval_us
        usleep(interval_us);
    }
}

} // namespace mm