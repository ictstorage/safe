#ifndef GLOBAL_SLAB_CACHE_HH
#define GLOBAL_SLAB_CACHE_HH

#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/macros.hh"
#include "mm/page.hh"
#include "mm/sizemap.hh"
#include "vector"
#include "common/normal_list.hh"
#include "mm/slab.hh"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <pthread.h>
#include <sys/types.h>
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

        cold_small_object_slab_lists_.resize(size_map.get_size_class_num());
        cold_small_object_slab_lists_locks_ = new pthread_spinlock_t[size_map.get_size_class_num()];
        for (int i = 0; i < size_map.get_size_class_num(); i++) {
            pthread_spin_init(&cold_small_object_slab_lists_locks_[i], PTHREAD_PROCESS_PRIVATE);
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
        // Init hot, cold and other slabs count vectors
        hot_slabs_count_ = new std::atomic<uint64_t>[size_map.get_size_class_num()];
        cold_slabs_count_ = new std::atomic<uint64_t>[size_map.get_size_class_num()];
        other_slabs_count_ = new std::atomic<uint64_t>[size_map.get_size_class_num()];
        for (uint32_t i = 0; i < size_map.get_size_class_num(); i++) {
            hot_slabs_count_[i].store(0);
            cold_slabs_count_[i].store(0);
            other_slabs_count_[i].store(0);
        }
        cold_slabs_added_ = 0;

        // common::debug("GlobalSlabCache: size_class_num: %d, mid_object_slabs_lists_num: %d", size_map.get_size_class_num(), mid_object_slabs_lists_num_);
    }

    ~GlobalSlabCache() {
        for (int i = 0; i < size_map.get_size_class_num(); i++) {
            pthread_spin_destroy(&small_object_slab_locks_[i]);
            pthread_spin_destroy(&cold_small_object_slab_lists_locks_[i]);
        }
        delete[] small_object_slab_locks_;
        delete[] cold_small_object_slab_lists_locks_;

        for (int i = 0; i < mid_object_slabs_lists_num_; i++) {
            pthread_spin_destroy(&mid_object_slab_locks_[i]);
        }
        delete[] mid_object_slab_locks_;
        delete[] hot_slabs_count_;
        delete[] cold_slabs_count_;
        delete[] other_slabs_count_;
    }
    DISALLOW_COPY_AND_MOVE(GlobalSlabCache);

    void set_min_evicting_size_class(int min_evicting_size) {
        min_evicting_size_class = size_map.get_size_class(min_evicting_size);
    }

    // Push back cold slab from cold slab list
    void push_back_cold_small_object_slab(uint32_t size_class, Slab *slab) {
        pthread_spin_lock(&cold_small_object_slab_lists_locks_[size_class]);
        cold_small_object_slab_lists_[size_class].push_back(slab);
        pthread_spin_unlock(&cold_small_object_slab_lists_locks_[size_class]);
        update_statistics(slab, size_class, 1);
        cold_slabs_added_ += size_map.class_to_pages(size_class);
    }

    // Pop 1 front cold slab from cold slab list
    Slab *pop_front_cold_small_object_slab(uint32_t size_class) {
        pthread_spin_lock(&cold_small_object_slab_lists_locks_[size_class]);
        if (cold_small_object_slab_lists_[size_class].empty()) {
            pthread_spin_unlock(&cold_small_object_slab_lists_locks_[size_class]);
            return nullptr;
        }
        auto slab = cold_small_object_slab_lists_[size_class].pop_front();
        pthread_spin_unlock(&cold_small_object_slab_lists_locks_[size_class]);
        update_statistics(slab, size_class, 0);
        return slab;
    }

    // Remove n tail cold slabs from cold slab list
    void remove_tail_cold_small_object_slab(uint32_t size_class, int n, Slab **batch, int *batch_num) {
        *batch_num = 0;
        pthread_spin_lock(&cold_small_object_slab_lists_locks_[size_class]);
        for (int i = 0; i < n; i++) {
            if (cold_small_object_slab_lists_[size_class].empty()) {
                break;
            }
            auto s = cold_small_object_slab_lists_[size_class].pop_back();
            batch[(*batch_num)] = s;
            (*batch_num)++;
        }
        pthread_spin_unlock(&cold_small_object_slab_lists_locks_[size_class]);
        for (int i = 0; i < (*batch_num); i++) {
            update_statistics(batch[i], size_class, 0);
        }
    }

    // Remove n tail cold slabs from cold slab list
    // If not enough slabs, return false
    bool batch_remove_tail_cold_small_object_slab(uint32_t size_class, int batch_num, Slab **batch) {
        int got = 0;
        pthread_spin_lock(&cold_small_object_slab_lists_locks_[size_class]);
        for (int i = 0; i < batch_num; i++) {
            if (cold_small_object_slab_lists_[size_class].empty()) {
                break;
            }
            auto s = cold_small_object_slab_lists_[size_class].pop_back();
            batch[i] = s; got++;
        }

        if (got < batch_num) {
            // Return the slabs back to the list
            for (int i = 0; i < got; i++) {
                cold_small_object_slab_lists_[size_class].push_back(batch[i]);
                batch[i] = nullptr;
            }
            pthread_spin_unlock(&cold_small_object_slab_lists_locks_[size_class]);
            return false;
        }

        pthread_spin_unlock(&cold_small_object_slab_lists_locks_[size_class]);
        for (int i = 0; i < batch_num; i++) {
            update_statistics(batch[i], size_class, 0);
        }
        return true;
    }


    bool batch_remove_tail_normal_small_object_slab(uint32_t size_class, int batch_num, Slab **batch) {
        int got = 0;
        pthread_spin_lock(&small_object_slab_locks_[size_class]);
        for (int i = 0; i < batch_num; i++) {
            if (small_object_slab_lists_[size_class].empty()) {
                break;
            }
            auto s = small_object_slab_lists_[size_class].pop_back();
            batch[i] = s; got++;
        }

        if (got < batch_num) {
            // if (size_class == 41) {
                // common::error("Not enough slabs in the global slab cache, got %d, requested %d", got, batch_num);
                // DEBUG_PANIC("Not enough slabs in the global slab cache");
            // }
            // Return the slabs back to the list
            for (int i = 0; i < got; i++) {
                small_object_slab_lists_[size_class].push_back(batch[i]);
                batch[i] = nullptr;
            }
            pthread_spin_unlock(&small_object_slab_locks_[size_class]);
            return false;
        }

        pthread_spin_unlock(&small_object_slab_locks_[size_class]);
        for (int i = 0; i < batch_num; i++) {
            update_statistics(batch[i], size_class, 0);
        }
        return true;
    }

    int get_cold_slab_page_num_count() {
        int count = 0;
        for (int i = 0; i < size_map.get_size_class_num(); i++) {
            count += cold_slabs_count_[i].load();
        }
        return count;
    }

    // Push back slabs to the global slab cache from thread slab cache or remote slabs.
    void push_back_slabs(common::LinkedList<mm::Slab *> &slabs) {
        while (!slabs.empty()) {
            auto slab = slabs.pop_front();
            DEBUG_ASSERT(slab->get_stat() == SlabStatus::THREAD_LOCAL, "Slab status is not THREAD_LOCAL");
            if (slab->get_num_pages() <= size_map.class_to_pages(size_map.get_size_class_num() - 1)) {
                // Small object slab
                auto size_class = slab->get_size_class();
                pthread_spin_lock(&small_object_slab_locks_[size_class]);
                // common::info("Push back slab %lx to global slab cache, %lu", slab->get_start_addr(), *(uint64_t *)(slab->get_start_addr()));
                small_object_slab_lists_[size_class].push_back(slab);
                pthread_spin_unlock(&small_object_slab_locks_[size_class]);
                update_statistics(slab, size_class, 1);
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
        DEBUG_ASSERT(slab->get_stat() != FREE, "Slab status is FREE");
        pthread_spin_lock(&small_object_slab_locks_[size_class]);
        // printf("Insert slab %p to global slab cache\n", slab);
        small_object_slab_lists_[size_class].insert_head(slab);
        pthread_spin_unlock(&small_object_slab_locks_[size_class]);
        update_statistics(slab, size_class, 1);
    }

    // Insert a slab to the global slab list back.
    void push_back_small_object_slab(uint32_t size_class, Slab *slab) {
        DEBUG_ASSERT(slab->get_stat() != FREE, "Slab status is FREE");
        pthread_spin_lock(&small_object_slab_locks_[size_class]);
        // printf("Push back slab %p to global slab cache\n", slab);
        small_object_slab_lists_[size_class].push_back(slab);
        pthread_spin_unlock(&small_object_slab_locks_[size_class]);
        update_statistics(slab, size_class, 1);
    }

    // Pop a slab from the global slab list tail.
    Slab *pop_back_small_object_slab(uint32_t size_class) {
        pthread_spin_lock(&small_object_slab_locks_[size_class]);
        if (small_object_slab_lists_[size_class].empty()) {
            pthread_spin_unlock(&small_object_slab_locks_[size_class]);
            return nullptr;
        }
        auto slab = small_object_slab_lists_[size_class].pop_back();
        // printf("Pop back slab %p from global slab cache\n", slab);
        pthread_spin_unlock(&small_object_slab_locks_[size_class]);
        update_statistics(slab, size_class, 0);
        return slab;
    }

    // Pop a slab from the global slab list tail.
    Slab *pop_back_mid_object_slab(uint32_t num_pages) {
        auto idx = num_pages - size_map.class_to_pages(size_map.get_size_class_num() - 1);
        pthread_spin_lock(&mid_object_slab_locks_[idx]);
        if (mid_object_slab_lists_[idx].empty()) {
            pthread_spin_unlock(&mid_object_slab_locks_[idx]);
            return nullptr;
        }
        auto slab = mid_object_slab_lists_[idx].pop_back();
        pthread_spin_unlock(&mid_object_slab_locks_[idx]);
        return slab;
    }

    void print_list_no_lock(uint32_t size_class) {
        auto slab = small_object_slab_lists_[size_class].get_head();
        // printf("%d size class: ", size_class);
        while (slab != nullptr) {
            printf("Slab %p ", slab->get_data());
            slab = slab->get_next();
        }
        printf("\n");
    }

    void update_statistics(Slab *slab, uint32_t size_class, bool add) {
        if (add) {
            if (slab->get_stat() == SlabStatus::HOT) {
                hot_slabs_count_[size_class].fetch_add(slab->get_num_pages());
            } else if (slab->get_stat() == SlabStatus::COLD) {
                cold_slabs_count_[size_class].fetch_add(slab->get_num_pages());
            } else {
                other_slabs_count_[size_class].fetch_add(slab->get_num_pages());
            }
        } else {
            if (slab->get_stat() == SlabStatus::HOT) {
                hot_slabs_count_[size_class].fetch_sub(slab->get_num_pages());
            } else if (slab->get_stat() == SlabStatus::COLD) {
                cold_slabs_count_[size_class].fetch_sub(slab->get_num_pages());
            } else {
                other_slabs_count_[size_class].fetch_sub(slab->get_num_pages());
            }
        }
    }

    struct GlobalSlabCacheStatus {
        uint64_t hot_slabs_count;
        uint64_t cold_slabs_count;
        uint64_t unfiltered_slabs_count;
        uint64_t other_slabs_count;
    };

    GlobalSlabCacheStatus report_statistics() {
        uint64_t hot_all = 0, cold_all = 0, unfiltered_all = 0, other_all = 0;
        for (size_t i = 0; i < min_evicting_size_class; i++) {
            other_all += other_slabs_count_[i].load();
            DEBUG_ASSERT(hot_slabs_count_[i].load() == 0, "Hot slabs should be zero");
            DEBUG_ASSERT(cold_slabs_count_[i].load() == 0, "Cold slabs should be zero");
        }
        for (size_t i = min_evicting_size_class; i < size_map.get_size_class_num(); ++i) {
            uint64_t hot = hot_slabs_count_[i].load();
            uint64_t cold = cold_slabs_count_[i].load();
            uint64_t unfiltered = other_slabs_count_[i].load();
            hot_all += hot;
            cold_all += cold;
            unfiltered_all += unfiltered;
        }

        return {hot_all, cold_all, unfiltered_all, other_all};
    }

    std::atomic<uint64_t> *cold_slabs_count_;
    std::atomic<uint64_t> cold_slabs_added_;

private:

    // Small object slab lists are ordered by last filtered time.
    // New inserted slabs are appended to the tail.
    // Filtering will filter slabs from the tail and insert filtered slabs to the head.
    // Evicting will evict slabs from the head.
    std::vector<common::LinkedList<mm::Slab*>> small_object_slab_lists_;
    pthread_spinlock_t *small_object_slab_locks_;

    std::vector<common::LinkedList<mm::Slab*>> cold_small_object_slab_lists_;
    pthread_spinlock_t *cold_small_object_slab_lists_locks_;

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
    std::atomic<uint64_t> *hot_slabs_count_;
    std::atomic<uint64_t> *other_slabs_count_;

    int min_evicting_size_class = 0;
};

extern GlobalSlabCache global_slab_cache;

} // namespace mm

#endif
