// Remote slab management
#ifndef REMOTE_SLAB_LIST_HH
#define REMOTE_SLAB_LIST_HH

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
#include <utility>
#include <vector>

namespace mm {

class RemoteSlabLists{
public:
    RemoteSlabLists(int node_id) : node_id_(node_id) {
        // Initialize small object slab lists
        slab_lists_.resize(size_map.get_size_class_num());
        slab_locks_ = new pthread_spinlock_t[size_map.get_size_class_num()];
        for (int i = 0; i < size_map.get_size_class_num(); i++) {
            pthread_spin_init(&slab_locks_[i], PTHREAD_PROCESS_PRIVATE);
        }
    }

    ~RemoteSlabLists() {
        for (int i = 0; i < size_map.get_size_class_num(); i++) {
            pthread_spin_destroy(&slab_locks_[i]);
        }
        delete[] slab_locks_;
    }
    DISALLOW_COPY_AND_MOVE(RemoteSlabLists);


    // Insert a new slab to the remote slab list.
    void insert_slab(mm::Slab *slab) {
        int size_class = slab->get_size_class();
        DEBUG_ASSERT(size_class >= 0 && size_class < size_map.get_size_class_num(), "Invalid size class");
        pthread_spin_lock(&slab_locks_[size_class]);
        slab_lists_[size_class].push_back(slab);
        pthread_spin_unlock(&slab_locks_[size_class]);
    }

    // Use for statistics, not runtime use.
    std::pair<uint64_t, uint64_t> statistics_slabs_in_list(int size_class) {
        uint64_t total_slots = 0;
        uint64_t total_avaliable_slots = 0;
        pthread_spin_lock(&slab_locks_[size_class]);
        auto head = slab_lists_[size_class].get_head();
        while (head != nullptr) {
            auto slab = head->get_data();
            auto slots = size_map.get_object_num_per_slab(size_class);
            auto avaliable_slots = slab->get_available_slot_num();
            if (slots != avaliable_slots) {
                total_slots += size_map.get_object_num_per_slab(size_class);
                total_avaliable_slots += avaliable_slots;
            }
            head = head->get_next();
        }
        pthread_spin_unlock(&slab_locks_[size_class]);
        auto object_size = size_map.class_to_size(size_class);
        return std::make_pair((total_slots - total_avaliable_slots) * object_size, total_avaliable_slots * object_size);
    }
private:
    // Small object slab lists are ordered by last filtered time.
    // New inserted slabs are appended to the tail.
    // Filtering will filter slabs from the tail and insert filtered slabs to the head.
    // Evicting will evict slabs from the head.
    std::vector<common::LinkedList<mm::Slab*>> slab_lists_;
    pthread_spinlock_t *slab_locks_;

    int node_id_;
};
} // namespace mm

#endif
