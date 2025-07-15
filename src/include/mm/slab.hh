#ifndef SLAB_HH
#define SLAB_HH

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <infiniband/verbs.h>
#include <pthread.h>
#include "common/bitmap.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/macros.hh"
#include "mm/sizemap.hh"

namespace mm {
class Slab;

// Use A Intrusive Linked List to manage slabs
struct SlabIntrusiveListNode {
    Slab *slab = nullptr; // Pointer to the slab object
    SlabIntrusiveListNode *next = nullptr; // Pointer to the next node in the list
    SlabIntrusiveListNode *prev = nullptr; // Pointer to the previous node in the list
};

enum SlabStatus {
    FREE,
    THREAD_LOCAL,
    HOT,
    COLD,
    REMOTE,
    TRANSFERRING,
    PARITY,
    INVALID,
};

// NOTE: slab id is a global unique id used outside of this class
// It is embedded in the pointer content, for runtime to find Slab* by slab id
// Slab id is assigned by the runtime, and should be unique
// Only remote slab has slab id
class Slab {
friend class SlabIntrusiveListLock;
public:
    Slab(void *addr, size_t size, uint32_t lkey, uint32_t rkey, int node_id_) : start_addr(addr), num_pages(size), lkey(lkey), rkey(rkey), node_id_(node_id_) {
        stat = SlabStatus::FREE;
        bitmap = nullptr;
        pthread_spin_init(&bitmap_lock_, PTHREAD_PROCESS_PRIVATE);
        remote_access_count.store(123);
    }
    ~Slab() {
        if (bitmap != nullptr) {
            delete bitmap;
        }
        pthread_spin_destroy(&bitmap_lock_);
    }
    DISALLOW_COPY_AND_MOVE(Slab);

    // For Debugging
    std::atomic<int> remote_access_count;

    SlabStatus get_stat() const {
        return stat;
    }

    // get number of pages
    uint32_t get_num_pages() const {
        return num_pages;
    }

    void* get_start_addr() const {
        return start_addr;
    }

    // Status transition from FREE to LOCAL
    // and LOCAL to FREE must under pageheap lock
    // THREAD_LOCAL to CENTRAL_CACHE not need lock
    // Allocate slab from remote node, REMOTE will be set
    // and TRANSFERRING will be set when transferring slab
    void set_stat(SlabStatus s, uint64_t slab_id = 0) {
        DEBUG_ASSERT(stat != s, "Slab status is already set");
        if (s == SlabStatus::REMOTE) {
            remote_access_count.store(0);
            DEBUG_ASSERT(slab_id, "Slab ID should not be zero when setting status to REMOTE");
            slab_id_ = slab_id;
        }
        stat = s;
        if (s == SlabStatus::FREE) {
            pthread_spin_lock(&bitmap_lock_);
            if (bitmap != nullptr) {
                delete bitmap;
            }
            bitmap = nullptr;
            pthread_spin_unlock(&bitmap_lock_);
            object_slot_num_per_slab_ = 0;
            stripe_ = nullptr;
            slab_id_ = 0;
        }

        if (s == SlabStatus::THREAD_LOCAL) {
            release_lock.store(321);
        }

        if (s == SlabStatus::TRANSFERRING) {
            DEBUG_ASSERT(s != SlabStatus::INVALID, "Slab status should not be REMOTE");
        }
    }

    void set_size_class(uint32_t size_class) {
        DEBUG_ASSERT(num_pages <= size_map.class_to_pages(size_map.get_size_class_num() - 1), "Slab should contain mid object");
        DEBUG_ASSERT(num_pages == size_map.class_to_pages(size_class), "Slab size is not correct");
        size_class_ = size_class;
        // DEBUG_ASSERT(bitmap == nullptr, "Bitmap should be nullptr");
        object_slot_num_per_slab_ = size_map.get_object_num_per_slab(size_class);
        DEBUG_ASSERT(object_slot_num_per_slab_ != 0, "Object slot num per slab is 0");
        pthread_spin_lock(&bitmap_lock_);
        bitmap = new common::BitMap(object_slot_num_per_slab_);
        pthread_spin_unlock(&bitmap_lock_);
        is_mid_object_ = false;
    }

    void set_slab_for_mid_object() {
        is_mid_object_ = true;
        object_slot_num_per_slab_ = 1;
        size_class_ = size_map.get_size_class_num();
    }

    void set_stripe(uint64_t *stripe) {
        stripe_ = stripe;
    }

    uint64_t* get_stripe() const {
        return stripe_;
    }

    uint32_t get_size_class() const {
        return size_class_;
    }

    bool is_mid_object() const {
        return is_mid_object_;
    }

    void mark_slot(uint32_t slot_idx) {
        pthread_spin_lock(&bitmap_lock_);
        if (bitmap == nullptr) {
            DEBUG_PANIC("Bitmap is nullptr, should not happen");
        }
        bitmap->set(slot_idx);
        pthread_spin_unlock(&bitmap_lock_);
    }

    void clear_slot(uint32_t slot_idx) {
        pthread_spin_lock(&bitmap_lock_);
        if (bitmap == nullptr) {
            if (stat != SlabStatus::FREE && stat != SlabStatus::THREAD_LOCAL) {
                common::error("Bitmap is nullptr, slab stat: %d", stat);
                DEBUG_PANIC("Bitmap is nullptr, should not happen");
            } else {
                pthread_spin_unlock(&bitmap_lock_);
                return; // If slab is free or thread local, bitmap is not initialized
            }
        }
        bitmap->clear(slot_idx);
        pthread_spin_unlock(&bitmap_lock_);
    }

    bool test_slot(uint32_t slot_idx) {
        pthread_spin_lock(&bitmap_lock_);
        if (bitmap == nullptr) {
            common::error("Bitmap 0x0, Stat: %d", stat);
        }
        bool ret = bitmap->test(slot_idx);
        pthread_spin_unlock(&bitmap_lock_);
        return ret;
    }

    bool is_empty() {
        pthread_spin_lock(&bitmap_lock_);
        if (bitmap == nullptr) {
            if (stat != SlabStatus::FREE && stat != SlabStatus::THREAD_LOCAL) {
                common::error("Bitmap is nullptr, slab stat: %d", stat);
                DEBUG_PANIC("Bitmap is nullptr, should not happen");
            } else {
                pthread_spin_unlock(&bitmap_lock_);
                return true; // If slab is free or thread local, bitmap is not initialized
            }
        }
        bool ret = bitmap->if_all_bits_clear();
        pthread_spin_unlock(&bitmap_lock_);
        return ret;
    }

    int get_node_id() const {
        return node_id_;
    }

    void set_node_id(int node_id) {
        node_id_ = node_id;
    }

    int get_available_slot_num() {
        pthread_spin_lock(&bitmap_lock_);
        int occupied = bitmap->count();
        pthread_spin_unlock(&bitmap_lock_);
        return object_slot_num_per_slab_ - occupied;
    }

    bool try_release_slab_lock() {
        // Try to acquire the release lock
        int expected = 321;
        return release_lock.compare_exchange_strong(expected, 100);
    }

    uint64_t get_slab_id() const {
        DEBUG_ASSERT(stat == SlabStatus::REMOTE, "Slab status should be REMOTE to get slab id");
        return slab_id_;
    }

    uint64_t set_slab_id(uint64_t id) {
        DEBUG_ASSERT(stat == SlabStatus::REMOTE, "Slab status should be REMOTE to set slab id");
        slab_id_ = id;
        return slab_id_;
    }

    uint32_t lkey;
    uint32_t rkey;

private:
    void *start_addr;
    uint32_t num_pages;
    volatile SlabStatus stat;
    int node_id_ = -1; // -1 means local node

    //============== Members for Not Free Slab =================
    // Indicate if this slab is used for mid object
    bool is_mid_object_;
    uint32_t size_class_;
    uint32_t object_slot_num_per_slab_= 0;
    pthread_spinlock_t bitmap_lock_;
    // Bitmap for tracking free slots
    // 0 means free, 1 means occupied
    common::BitMap *bitmap;
    uint64_t *stripe_ = nullptr; // For EC coding, stripe metadata
    // When multiple threads try to release the slab,
    // only one thread can release the slab
    std::atomic<int> release_lock{0};
    //=========================================================
    //================= Members for Remote Slab =================
    SlabIntrusiveListNode list_node;
    uint64_t slab_id_ = 0; // Slab ID for remote slab, used for RMA
    // ==========================================================
};

class SlabComparatorWithSize {
public:
    bool operator()(const Slab* lhs, const Slab* rhs) const {
        return lhs->get_num_pages() < rhs->get_num_pages();
    }
};

} // namespace mm

#endif // SLAB_HH