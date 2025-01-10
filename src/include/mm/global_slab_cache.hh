#ifndef GLOBAL_SLAB_CACHE_HH
#define GLOBAL_SLAB_CACHE_HH

#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/macros.hh"
#include "mm/config.hh"
#include "mm/sizemap.hh"
#include "vector"
#include "common/normal_list.hh"
#include "mm/slab.hh"
#include <cstdint>
#include <pthread.h>
#include <vector>

namespace mm {

class GlobalSlabCache {
    friend class Filtering;
    friend class Evicting;
public:
    GlobalSlabCache() {
        // Initialize small object slab lists
        small_object_slab_lists_.resize(size_map.get_size_class_num());
        small_object_slab_locks_ = new pthread_spinlock_t[size_map.get_size_class_num()];
        for (int i = 0; i < size_map.get_size_class_num(); i++) {
            pthread_spin_init(&small_object_slab_locks_[i], PTHREAD_PROCESS_PRIVATE);
        }

        // Initialize mid object slab lists
        auto max_mid_object_size = size_map.get_max_mid_object_size();
        auto max_small_object_size = size_map.class_to_size(size_map.get_size_class_num() - 1);
        mid_object_slabs_lists_num_ = (max_mid_object_size - max_small_object_size) / mm::page_size_;
        mid_object_slab_lists_.resize(mid_object_slabs_lists_num_);
        mid_object_slab_locks_ = new pthread_spinlock_t[mid_object_slabs_lists_num_];
        for (int i = 0; i < mid_object_slabs_lists_num_; i++) {
            pthread_spin_init(&mid_object_slab_locks_[i], PTHREAD_PROCESS_PRIVATE);
        }
        common::debug("GlobalSlabCache: size_class_num: %d, mid_object_slabs_lists_num: %d\n", size_map.get_size_class_num(), mid_object_slabs_lists_num_);
    }

    ~GlobalSlabCache() {
        for (int i = 0; i < size_map.get_size_class_num(); i++) {
            pthread_spin_destroy(&small_object_slab_locks_[i]);
        }
        delete[] small_object_slab_locks_;

        for (int i = 0; i < mid_object_slabs_lists_num_; i++) {
            pthread_spin_destroy(&mid_object_slab_locks_[i]);
        }
        delete[] mid_object_slab_locks_;
    }
    DISALLOW_COPY_AND_MOVE(GlobalSlabCache);


    // Push back slabs to the global slab cache from thread slab cache or remote slabs.
    void push_back_slabs(common::LinkedList<mm::Slab *> &slabs) {
        for (auto it = slabs.get_head(); it->get_next() != nullptr; it = it->get_next()) {
            auto slab = it->get_data();
            slab->set_slab_unfiltered();
            if (slab->get_num_pages() <= size_map.class_to_pages(size_map.get_size_class_num() - 1)) {
                // Small object slab
                auto size_class = slab->get_size_class();
                pthread_spin_lock(&small_object_slab_locks_[size_class]);
                small_object_slab_lists_[size_class].push_back(slab);
                pthread_spin_unlock(&small_object_slab_locks_[size_class]);
            } else if (slab->get_num_pages() <= size_map.get_max_mid_object_size() / mm::page_size_) {
                // Mid object slab
                auto idx = slab->get_num_pages() - size_map.class_to_pages(size_map.get_size_class_num() - 1);
                pthread_spin_lock(&mid_object_slab_locks_[idx]);
                mid_object_slab_lists_[idx].push_back(slab);
                pthread_spin_unlock(&mid_object_slab_locks_[idx]);
            } else {
                // Large object slab
                DEBUG_PANIC("Large object slab is not supported yet");
            }
        }
    }

    // Insert a slab to the global slab list head.
    void insert_head_small_object_slab(uint32_t size_class, Slab *slab) {
        pthread_spin_lock(&small_object_slab_locks_[size_class]);
        small_object_slab_lists_[size_class].insert_head(slab);
        pthread_spin_unlock(&small_object_slab_locks_[size_class]);
    }

    // Pop a slab from the global slab list tail.
    Slab *pop_back_small_object_slab(uint32_t size_class) {
        pthread_spin_lock(&small_object_slab_locks_[size_class]);
        auto slab = small_object_slab_lists_[size_class].pop_back();
        pthread_spin_unlock(&small_object_slab_locks_[size_class]);
        return slab;
    }

    // Pop a slab from the global slab list tail.
    Slab *pop_back_mid_object_slab(uint32_t num_pages) {
        auto idx = num_pages - size_map.class_to_pages(size_map.get_size_class_num() - 1);
        pthread_spin_lock(&mid_object_slab_locks_[idx]);
        auto slab = mid_object_slab_lists_[idx].pop_back();
        pthread_spin_unlock(&mid_object_slab_locks_[idx]);
        return slab;
    }

    // Search a cold slab from the global slab list from head.
    // If found, return it.
    // Else, return nullptr.
    // Slab *search_cold_small_object_slab(uint32_t size_class) {
    //     pthread_spin_lock(&small_object_slab_locks_[size_class]);
    //     auto slab = small_object_slab_lists_[size_class].get_head();
    //     while (slab != nullptr) {
    //         if (slab->get_stat() == SlabStatus::FREE) {
    //             small_object_slab_lists_[size_class].remove(slab);
    //             pthread_spin_unlock(&small_object_slab_locks_[size_class]);
    //             return slab;
    //         }
    //         slab = slab->get_next();
    //     }
    //     pthread_spin_unlock(&small_object_slab_locks_[size_class]);
    //     return slab;
    // }

private:

    // Small object slab lists are ordered by last filtered time.
    // New inserted slabs are appended to the tail.
    // Filtering will filter slabs from the tail and insert filtered slabs to the head.
    // Evicting will evict slabs from the head.
    std::vector<common::LinkedList<mm::Slab*>> small_object_slab_lists_;
    pthread_spinlock_t *small_object_slab_locks_;

    // Mid object slabs
    // Mid object slabs are divided into several lists according to the number of pages.
    // The number of pages of a mid object slab is in the range of [max_small_object_size, max_mid_object_size).
    // The mid object slab only contains one mid object, so no need filtering.
    // The list will be ordered by last evicting check time.
    // New inserted slabs are appended to the tail.
    // Evicting will evict slabs from the head.
    // If object not cold, it will be inserted to the tail again.
    // Else, it will be evicted.
    uint32_t mid_object_slabs_lists_num_;
    std::vector<common::LinkedList<mm::Slab*>> mid_object_slab_lists_;
    pthread_spinlock_t *mid_object_slab_locks_;
};

extern GlobalSlabCache global_slab_cache;

} // namespace mm

#endif