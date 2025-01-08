#include "mm/filtering.hh"
#include "mm/global_slab_cache.hh"
#include "mm/sizemap.hh"
#include <cstdint>
#include <unistd.h>
#include <chrono>

namespace mm {

thread_local Filtering *filtering_instance = nullptr;

void Filtering::filtering_execute(uint64_t interval_us) {
    filtering_instance = new Filtering(interval_us);
    // Start filtering
    while (true) {
        // Iterate all size classes from large to small
        for (int i = size_map.get_size_class_num() - 1; i >= 0; i--) {
            // Pop a slab from the global slab list tail
            auto slab = global_slab_cache.pop_back_small_object_slab(i);
            if (slab == nullptr) {
                continue;
            }
            // Check if slab with interval exceeds the threshold
            // If exceeds, start filtering every objects on the slab
            // else, filter next size class slab
            auto now = std::chrono::system_clock::now();
            auto last_filtered_time = slab->get_last_filtered_time();
            auto ival = std::chrono::duration_cast<std::chrono::microseconds>(now - last_filtered_time).count();
            if (ival <= interval_us) {
                // Insert to the global slab list front
                global_slab_cache.insert_small_object_slab(i, slab);
                continue;
            }
            //  Start filtering
            // 1. For each object in the slab, check if it is free or not
            // 2. Then check if it is hot or cold
            // 3. If hot, insert to the hot buffer
            // 4. If cold, insert to the cold buffer
            // 5. Update the last filtered time
            // 6. Return the slab to pageheap
        }

        // Sleep for interval_us
        usleep(interval_us);

    }
}

} // namespace mm