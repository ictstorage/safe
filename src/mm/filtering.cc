#include "mm/filtering.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/mem_op.hh"
#include "mm/global_slab_cache.hh"
#include "mm/mm.hh"
#include "mm/sizemap.hh"
#include "api/pointer.hh"
#include "mm/slab.hh"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <sys/types.h>
#include <unistd.h>
#include <chrono>
#include <inttypes.h>

namespace mm {

thread_local Filtering *filtering_instance = nullptr;
volatile int filtering_termination = 0;
std::atomic<uint64_t> filtered_slab_count(0);

void Filtering::filtering_one_size_class(int size_class, bool cold) {
    uint64_t filtered_pages = 0;
    uint64_t pages_num = 0;
    if (cold) {
        pages_num = global_slab_cache.cold_slabs_count_[size_class].load();
    } else {
        pages_num = global_slab_cache.hot_slabs_count_[size_class].load();
        pages_num += global_slab_cache.other_slabs_count_[size_class].load();
    }
    while (filtering_termination == 0) {
        uint32_t hotness_decrease = 1;
        uint32_t hotness_threshold_low = 2;

        auto filter_pages_threshold = pages_num / 2; // Can be adjusted to a smaller value
        if (filtered_pages > filter_pages_threshold) {
            return;
        }
        // Pop a slab from the global slab list tail
        Slab *slab = nullptr;
        if (cold) {
            slab = global_slab_cache.pop_front_cold_small_object_slab(size_class);
        } else {
            slab = global_slab_cache.pop_back_small_object_slab(size_class);
        }
        if (slab == nullptr) {
            return;
        }

        //  Start filtering
        // 1. For each object in the slab, check if it is free or not
        // 2. Then check if it is hot or cold
        // 3. If hot, insert to the hot buffer
        // 4. If cold, insert to the cold buffer
        //  4.1 If buffer is full, return the slab to global slab list
        // 5. Return the slab to pageheap
        if (slab->get_stat() == SlabStatus::FREE) {
            common::error("Slab status is FREE, size_class: %d, slab %p", size_class, slab);
            DEBUG_PANIC( "Slab status is FREE");
        }

        filtered_pages += slab->get_num_pages();
        //=========================================================================================================
        // SPECIAL CASE: slab with only one object
        if (size_map.get_object_num_per_slab(size_class) == 1) {
            if (!slab->test_slot(0)) {
                // Check if the object is free
                mm::l_pageheap->release_slab(slab);
                continue;
            }

            void *object_addr = reinterpret_cast<void*>(reinterpret_cast<uint64_t>(slab->get_start_addr()));
            uint64_t object_content = *(uint64_t*)object_addr;
            auto rp_from_objmeta = reinterpret_cast<safe::RemotablePointer*>(object_content);

            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                auto _it = safe::reverse_pointer_map.find(object_addr);
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                if (_it == safe::reverse_pointer_map.end()) {
                    // Object is free
                    auto addr_from_objmeta = rp_from_objmeta->load_pointer() & safe::RemotablePointer::address_mask;
                    DEBUG_ASSERT(addr_from_objmeta != reinterpret_cast<uint64_t>(object_addr), "Object address inconsistent");
                    mm::l_pageheap->release_slab(slab);
                    continue;
                }
                auto rp_from_map = _it->second;
                DEBUG_ASSERT(rp_from_map == rp_from_objmeta, "RemotablePointer is not the same");
            #endif
            auto _rp = rp_from_objmeta;
            auto addr_from_pointer = rp_from_objmeta->load_pointer() & safe::RemotablePointer::address_mask;
            if (addr_from_pointer != reinterpret_cast<uint64_t>(object_addr)) {
                mm::l_pageheap->release_slab(slab);
                continue;
            }
            uint64_t _rp_m = 0;
            uint32_t hotness = 0;

            // RemotablePointer interaction.
            while (true) {
                void *obj_addr = 0;
                uint64_t pointer_content = 0;
                do {
                    pointer_content = _rp->load_pointer();
                    if (pointer_content & safe::RemotablePointer::evicting_mask | pointer_content & safe::RemotablePointer::moving_mask) {
                        DEBUG_PANIC("M/E bit should not be set");
                    }
                } while (pointer_content & safe::RemotablePointer::access_mask);

                // Set M bit
                _rp_m = pointer_content | safe::RemotablePointer::moving_mask;
                if (!_rp->cas_pointer(pointer_content, _rp_m)) {
                    continue;
                }
                hotness = safe::RemotablePointer::get_hotness_byte(pointer_content);
                DEBUG_ASSERT(hotness <= 0xFFULL, "Hotness byte overflow");
                obj_addr = reinterpret_cast<void*>((pointer_content & safe::RemotablePointer::address_mask) | safe::RemotablePointer::address_prefix);
                DEBUG_ASSERT(obj_addr == object_addr, "Object address inconsistent");
                break;
            }
            if (hotness > hotness_threshold_low) {
                if (slab->get_stat() != SlabStatus::HOT) {
                    slab->set_stat(SlabStatus::HOT);
                }
            } else {
                if (slab->get_stat() != SlabStatus::COLD) {
                    slab->set_stat(SlabStatus::COLD);
                }
            }
            // Set hotness byte
            auto _rp_new_addr = _rp_m;
            _rp_new_addr &= ~safe::RemotablePointer::moving_mask;
            uint32_t new_hotness;
            if (hotness < hotness_decrease) {
                new_hotness = 0;
            } else {
                new_hotness -= hotness_decrease;
            }
            _rp_new_addr = safe::RemotablePointer::set_hotness_byte(_rp_new_addr, new_hotness);
            DEBUG_ASSERT(safe::RemotablePointer::check_pointer_integrity(_rp_new_addr), "Pointer not integrity");
            if (!_rp->cas_pointer(_rp_m, _rp_new_addr)) {
                // common::info("Accessing during moving");
                // Release this slab
                mm::l_pageheap->release_slab(slab);
                continue;
            }
            if (hotness > hotness_threshold_low) {
                global_slab_cache.insert_head_small_object_slab(size_class, slab);
            } else {
                global_slab_cache.push_back_cold_small_object_slab(size_class, slab);
            }
            filtered_slab_count.fetch_add(slab->get_num_pages());
            continue;
        }
        // END SPECIAL CASE
        //=========================================================================================================

        for (int j = 0; j < size_map.get_object_num_per_slab(size_class); j++) {
            // Check if the object is free
            // Synchronization between filtering and user threads
            // will be explained in the pointer.cc:dereference() and free() function
            if (!slab->test_slot(j)) {
                continue;
            }

            void *object_addr = reinterpret_cast<void*>(reinterpret_cast<uint64_t>(slab->get_start_addr()) + j * size_map.class_to_size(size_class));
            uint64_t object_content = *(uint64_t*)object_addr;
            auto rp_from_objmeta = reinterpret_cast<safe::RemotablePointer*>(object_content);

            #if (DEBUG_OBJ_METADATA)
                // Get RemotablePointer pointer from reverse_pointer_map.
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                auto _it = safe::reverse_pointer_map.find(object_addr);

                if (_it == safe::reverse_pointer_map.end()) {
                    // Object is free
                    pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                    auto addr_from_objmeta = rp_from_objmeta->load_pointer() & safe::RemotablePointer::address_mask;
                    DEBUG_ASSERT(addr_from_objmeta != reinterpret_cast<uint64_t>(object_addr), "Object address inconsistent");
                    continue;
                }
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                auto rp_from_map = _it->second;
                DEBUG_ASSERT(rp_from_map == rp_from_objmeta, "RemotablePointer is not the same");
            #endif

            uint32_t hotness = 0;
            uint64_t _rp_m = 0;
            auto _rp = rp_from_objmeta;
            if (_rp == 0) {
                common::error("Null Pointer in %lx", object_addr);
                // DEBUG_PANIC("Null pointer when filtering");
                continue;
            }
            auto addr_from_pointer = _rp->load_pointer() & safe::RemotablePointer::address_mask;
            if (addr_from_pointer != reinterpret_cast<uint64_t>(object_addr)) {
                continue;
            }

            // RemotablePointer interaction.
            while (true) {
                void *obj_addr = 0;
                uint64_t pointer_content = 0;
                do {
                    pointer_content = _rp->load_pointer();
                    if (pointer_content & safe::RemotablePointer::evicting_mask | pointer_content & safe::RemotablePointer::moving_mask) {
                        DEBUG_PANIC("M/E bit should not be set");
                    }
                } while (pointer_content & safe::RemotablePointer::access_mask);

                // Set M bit
                _rp_m = pointer_content | safe::RemotablePointer::moving_mask;
                if (!_rp->cas_pointer(pointer_content, _rp_m)) {
                    continue;
                }
                hotness = safe::RemotablePointer::get_hotness_byte(pointer_content);
                DEBUG_ASSERT(hotness <= 0xFFULL, "Hotness byte overflow");
                obj_addr = reinterpret_cast<void*>((pointer_content & safe::RemotablePointer::address_mask) | safe::RemotablePointer::address_prefix);
                if (obj_addr != object_addr) {
                    common::error("Filtering object address inconsistent, actual addr: %p, pointer: %p", object_addr, obj_addr);
                    DEBUG_PANIC("Filtering object address inconsistent");
                }
                break;
            }

            // Moving object to buffer
            uint64_t new_obj_addr = 0;
            if (hotness > hotness_threshold_low) {
                if (hot_buffer_next_pos_[size_class] == size_map.get_object_num_per_slab(size_class)) {
                    // Buffer is full, return slab to global slab list
                    global_slab_cache.insert_head_small_object_slab(size_class, hot_buffer_[size_class]);
                    hot_buffer_[size_class] = nullptr;
                    hot_buffer_next_pos_[size_class] = 0;
                }

                if (hot_buffer_[size_class] == nullptr) {
                    // clock get time
                    auto start = std::chrono::system_clock::now();
                    int try_count = 0;
                    while (hot_buffer_[size_class] == nullptr) {
                        try_count++;
                        if (try_count % 100 == 0) {
                            auto cur = std::chrono::system_clock::now();
                            auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(cur - start);
                            if (duration.count() > filtering_instance->buffer_allocation_timeout) {
                                common::error("Failed to allocate hot buffer");
                                mm::l_pageheap->print_pageheap_slab_num();
                                DEBUG_PANIC("Failed to allocate hot buffer");
                                exit(1);
                            }

                        }
                        // hot_buffer_[size_class] = l_pageheap->allocate_slab(size_map.class_to_pages(size_class));
                        hot_buffer_[size_class] = l_thread_slab_cache->allocate_slab(size_class);
                    }
                    DEBUG_ASSERT(hot_buffer_[size_class], "Failed to allocate hot buffer");
                    hot_buffer_[size_class]->set_stat(SlabStatus::HOT);
                    // hot_buffer_[size_class]->set_size_class(size_class);
                    hot_buffer_next_pos_[size_class] = 0;
                }
                hot_buffer_[size_class]->mark_slot(hot_buffer_next_pos_[size_class]);
                new_obj_addr = reinterpret_cast<uint64_t>(
                                   hot_buffer_[size_class]->get_start_addr()) +
                               hot_buffer_next_pos_[size_class] *
                                   size_map.class_to_size(size_class);
                auto object_size = size_map.class_to_size(size_class);
                if (new_obj_addr % 8 != 0 || (uint64_t)object_addr % 8 != 0 || object_size % 8 != 0) {
                    memcpy(reinterpret_cast<void*>(new_obj_addr), object_addr, size_map.class_to_size(size_class));
                } else {
                    // Use memcpy_movsq for better performance
                    common::memcpy_movsq(reinterpret_cast<void*>(new_obj_addr), object_addr, size_map.class_to_size(size_class) / 8);
                }
                hot_buffer_next_pos_[size_class]++;
            } else {
                if (cold_buffer_next_pos_[size_class] == size_map.get_object_num_per_slab(size_class)) {
                    // Buffer is full, return slab to global slab list
                    global_slab_cache.push_back_cold_small_object_slab(size_class, cold_buffer_[size_class]);
                    cold_buffer_[size_class] = nullptr;
                    cold_buffer_next_pos_[size_class] = 0;
                }

                if (cold_buffer_[size_class] == nullptr) {
                    auto start = std::chrono::system_clock::now();
                    int try_count = 0;
                    while (cold_buffer_[size_class] == nullptr) {
                        try_count++;
                        if (try_count % 100 == 0) {
                            auto cur = std::chrono::system_clock::now();
                            auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(cur - start);
                            if (duration.count() > filtering_instance->buffer_allocation_timeout) {
                                common::error("Failed to allocate cold buffer, page num: %d", size_map.class_to_pages(size_class));
                                mm::report_memory_statistics();
                                DEBUG_PANIC("Failed to allocate cold buffer");
                                exit(1);
                            }
                        }
                        // cold_buffer_[size_class] = l_pageheap->allocate_slab(size_map.class_to_pages(size_class));
                        cold_buffer_[size_class] = l_thread_slab_cache->allocate_slab(size_class);
                    }
                    DEBUG_ASSERT(cold_buffer_[size_class], "Failed to allocate cold buffer");
                    cold_buffer_[size_class]->set_stat(SlabStatus::COLD);
                    // cold_buffer_[size_class]->set_size_class(size_class);
                    cold_buffer_next_pos_[size_class] = 0;
                }
                cold_buffer_[size_class]->mark_slot(cold_buffer_next_pos_[size_class]);
                new_obj_addr = reinterpret_cast<uint64_t>(
                                   cold_buffer_[size_class]->get_start_addr()) +
                               cold_buffer_next_pos_[size_class] *
                                   size_map.class_to_size(size_class);
                auto object_size = size_map.class_to_size(size_class);
                if (new_obj_addr % 8 != 0 || (uint64_t)object_addr % 8 != 0 || object_size % 8 != 0) {
                    memcpy(reinterpret_cast<void*>(new_obj_addr), object_addr, size_map.class_to_size(size_class));
                } else {
                    // Use memcpy_movsq for better performance
                    common::memcpy_movsq(reinterpret_cast<void*>(new_obj_addr), object_addr, size_map.class_to_size(size_class) / 8);
                }
                cold_buffer_next_pos_[size_class]++;
            }

            // Interact with object pointer
            auto _rp_new_addr = new_obj_addr | (_rp_m & ~safe::RemotablePointer::address_mask);
            _rp_new_addr &= ~safe::RemotablePointer::moving_mask;
            uint32_t new_hotness;
            if (hotness < hotness_decrease) {
                new_hotness = 0;
            } else {
                new_hotness = hotness - hotness_decrease;
            }
            _rp_new_addr = safe::RemotablePointer::set_hotness_byte(_rp_new_addr, new_hotness);
            DEBUG_ASSERT(safe::RemotablePointer::check_pointer_integrity(_rp_new_addr), "Pointer not integrity");
            if (!_rp->cas_pointer(_rp_m, _rp_new_addr)) {
                // common::info("Accessing during moving");
                // If failed, return the object to slab
                if (hotness > hotness_threshold_low) {
                    hot_buffer_next_pos_[size_class]--;
                    hot_buffer_[size_class]->clear_slot(hot_buffer_next_pos_[size_class]);
                } else {
                    cold_buffer_next_pos_[size_class]--;
                    cold_buffer_[size_class]->clear_slot(cold_buffer_next_pos_[size_class]);
                }
            } else {
                #if (DEBUG_OBJ_METADATA)
                    pthread_spin_lock(&safe::reverse_pointer_map_lock);
                    safe::reverse_pointer_map.erase(object_addr);
                    safe::reverse_pointer_map[reinterpret_cast<void*>(new_obj_addr)] = _rp;
                    pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                #endif
            }
        }


        filtered_slab_count.fetch_add(slab->get_num_pages());
        // Return slab to pageheap
        l_pageheap->release_slab(slab);
    }
}

void Filtering::filtering_execute(uint64_t interval_us, int min_evicting_size) {
    mm::l_thread_slab_cache = new ThreadSlabCache(mm::size_map.get_size_class_num(), mm::l_pageheap);
    filtering_instance = new Filtering(interval_us);
    uint32_t min_filtering_size = min_evicting_size;
    auto min_filtering_size_class = size_map.get_size_class(min_filtering_size);
    // common::info("Start filtering, min size class: %d", min_filtering_size_class);
    // Start filtering
    while (!filtering_termination) {
        // Iterate all size classes from large to small
        for (int i = size_map.get_size_class_num() - 1; i >= min_filtering_size_class; i--) {
            // Filter hot and unfiltered slabs
            filtering_instance->filtering_one_size_class(i, false);
            if (filtering_termination) {return;}

            // Filter cold slabs
            // filtering_instance->filtering_one_size_class(i, true);
            // if (filtering_termination) {return;}
            // Double filtering: filter size class i twice to find cold objects
            // usleep(1000*200);
            // filtering_instance->filtering_one_size_class(i);
            // if (filtering_termination) {return;}
        }
        // Sleep for interval_us
        // usleep(interval_us);
    }
}

} // namespace mm