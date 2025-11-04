#ifndef REMOTABLE_POINTER_HH
#define REMOTABLE_POINTER_HH

#include "common/concurrent_map.hh"
#include "common/debug_assert.hh"
#include "common/macros.hh"
#include <atomic>
#include <cstdint>
#include <pthread.h>
#include <sys/types.h>
#include <unordered_map>
#include "mm/mm.hh"
#include "swap/ec_stripe.hh"
#include <chrono>

namespace safe {

void set_degraded_read_mode(bool degraded_read_mode, int failure_node_id);

#if (BREAKDOWN_EXP)
struct RemoteDereferenceBreakDown {
    uint32_t get_slab = 0;
    uint32_t wait_memory_free = 0;
    uint32_t slab_allocation = 0;
    uint32_t slab_transfer = 0;
    uint32_t do_ec = 0;
    uint32_t pointer_set_local = 0;
    uint32_t put_slab_into_global_list = 0;
    uint32_t release_resource = 0;
    uint32_t local_dereference = 0;
    uint32_t total;
    int size_class;
};
extern volatile int breakdown_exp_stop__;
// Lock free queue
extern std::vector <RemoteDereferenceBreakDown>* remote_dereference_breakdown_per_thread;
extern int breakdown_exp_thread_num;
#endif

extern volatile int eval;

void dump_breakdown();

inline void start_eval() {
    eval = 1;
}

enum Granularity {
    slab_granularity = 1,
    object_granularity = 2
};

extern Granularity granularity_;

static inline Granularity get_granularity() {
    return granularity_;
}

class RemotablePointer {
public:
    // If the object is small object, the size_class should be the size class of the object.
    // If the object is mid object, the size_class should be the max_size_class + 1.
    RemotablePointer(void* object_addr, uint32_t size_class);
    ~RemotablePointer();
    DISALLOW_COPY_AND_MOVE(RemotablePointer);

    void* dereference(uint32_t object_allocation_timeout = 1000);
    void cancel_dereference();
    inline uint64_t load_pointer() {
        return pointer_.load();
    }
    inline uint64_t cas_pointer(uint64_t old_value, uint64_t new_value) {
        return pointer_.compare_exchange_strong(old_value, new_value);
    }

    // ENHANCEMENT: Add size_class bits !!
    // Local RemotablePointer format:
    // | Present | Access | Moving | Evicting | ...    | Hotness | Object Address |
    // | 1 bit   | 1 bit  | 1 bit  | 1 bit    | 4 bits | 8 bits  | 48 bits        |

    // Remote RemotablePointer format - cross-coding:
    // | Present | Access | ...   | Object Slot | Slab ID |
    // | 1 bit   | 1 bit  | 1 bit | 13 bits     | 48 bits |

    // Remote RemotablePointer format - self-coding:
    // | Present | Access | ...   | Object Slot | Stripe ID |
    // | 1 bit   | 1 bit  | 1 bit | 13 bits     | 48 bits   |

    constexpr static uint64_t present_mask = (1ULL << 63);
    constexpr static uint64_t access_mask = (1ULL << 62);
    constexpr static uint64_t moving_mask = (1ULL << 61);
    constexpr static uint64_t evicting_mask = (1ULL << 60);
    constexpr static uint64_t address_mask = ((1ULL << 48) - 1);
    constexpr static uint64_t hotness_shift = 48;
    constexpr static uint64_t object_slot_shift = 48;
    constexpr static uint64_t slab_id_mask = (1ULL << 48) - 1;
    constexpr static uint64_t stripe_id_mask = (1ULL << 48) - 1;

    static uint64_t address_prefix;

    static inline uint8_t get_hotness_byte(uint64_t p) {
        return (p >> hotness_shift) & 0xFFULL;
    }

    static inline uint32_t get_object_slot(uint64_t p) {
        return (p >> object_slot_shift) & (0x1FFFULL);
    }

    static inline uint64_t get_slab_id(uint64_t p) {
        return p & slab_id_mask;
    }

    static inline uint64_t get_stripe_id(uint64_t p) {
        return p & stripe_id_mask;
    }

    static inline uint64_t set_hotness_byte(uint64_t p, uint8_t h) {
        DEBUG_ASSERT(h <= 0xFFULL, "Hotness byte overflow");
        uint64_t _h = h;
        return (p & ~(0xFFULL << hotness_shift)) | (_h << hotness_shift);
    }

    static inline uint64_t set_slab_id(uint64_t p, uint64_t slab_id) {
        return (p & ~slab_id_mask) | slab_id;
    }

    static inline uint64_t set_stripe_id(uint64_t p, ec::stripe_id_t stripe_id) {
        return (p & ~stripe_id_mask) | stripe_id;
    }

    static inline uint64_t set_object_slot(uint64_t p, uint32_t object_slot) {
        uint64_t _slot = object_slot;
        return (p & ~(0x1FFFULL << object_slot_shift)) | (_slot << object_slot_shift);
    }

    static inline bool check_pointer_integrity(uint64_t p) {
        // A bit, E bit and M bit should not be set at the same time
        if ((p & access_mask) && (p & evicting_mask)) {
            return false;
        } else if ((p & access_mask) && (p & moving_mask)) {
            return false;
        } else if ((p & evicting_mask) && (p & moving_mask)) {
            return false;
        }
        return true;
    }

    uint32_t get_size_class() {
        return size_class_;
    }

    #if (BREAKDOWN_EXP)
        void swap_out_object_record() {
            if_swapped_in = false;
            swap_in_slab_id = 0xFFFFFFFFULL;
            if_accessed_after_swap_in = false;
        }
    #endif
    // for debugging
    mm::Slab *r_slab_ = nullptr;
    int r_offset = -1;

private:
    std::atomic<uint64_t> pointer_;
    // Should get from slab metadata, store in here for simplicity.
    uint32_t size_class_;
    // Free object by deconstructing RemotablePointer.
    #if (BREAKDOWN_EXP)
        bool if_swapped_in = false;
        uint64_t swap_in_slab_id = 0xFFFFFFFFULL;
        bool if_accessed_after_swap_in = false;

        // Used for statistics
        void swap_in_object_record(uint64_t slab_id);
        void access_swap_in_object_record(uint32_t access_latency);
    #endif
    void free();
#if (BREAKDOWN_EXP)
    void fetch_remote_slab(uint64_t remote_slab_id,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout, RemoteDereferenceBreakDown &breakdown);
    void fetch_remote_slab_degraded(uint64_t remote_slab_id,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout, bool is_degraded, int failure_node_id);
#else
    void fetch_remote_slab(uint64_t remote_slab_id,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout);
    void fetch_remote_slab_degraded(uint64_t remote_slab_id,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout, bool is_degraded, int failure_node_id);
#endif

#if (BREAKDOWN_EXP)
    void fetch_remote_object_cross_coding(uint64_t remote_slab_id, uint32_t offset,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout, RemoteDereferenceBreakDown &breakdown);
    void fetch_remote_object_cross_coding_degraded(uint64_t remote_slab_id, uint32_t offset,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout, int failure_node_id, RemoteDereferenceBreakDown &breakdown);
    void fetch_remote_object_self_coding_degraded(ec::stripe_id_t stripe_id,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout, int failure_node_id, RemoteDereferenceBreakDown &breakdown);
    void fetch_remote_object_self_coding(ec::stripe_id_t stripe_id,
        std::chrono::high_resolution_clock::time_point start,
    uint32_t remote_dereference_timeout, RemoteDereferenceBreakDown &breakdown);
        void fetch_remote_object_self_coding_with_slab_stripe(ec::stripe_id_t stripe_id,
        int idx, std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout, RemoteDereferenceBreakDown &breakdown);
    void fetch_remote_object_self_coding_with_slab_stripe_degraded(ec::stripe_id_t stripe_id, int idx,
        std::chrono::high_resolution_clock::time_point start, uint32_t remote_dereference_timeout, int failure_node_id);
#else
    void fetch_remote_object_cross_coding(uint64_t remote_slab_id, uint32_t offset,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout);
    void fetch_remote_object_cross_coding_degraded(uint64_t remote_slab_id, uint32_t offset,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout, int failure_node_id);
    void fetch_remote_object_self_coding(ec::stripe_id_t stripe_id,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout);
    void fetch_remote_object_self_coding_degraded(ec::stripe_id_t stripe_id,
        std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout, int failure_node_id);
    void fetch_remote_object_self_coding_with_slab_stripe(ec::stripe_id_t stripe_id,
        int idx, std::chrono::high_resolution_clock::time_point start,
        uint32_t remote_dereference_timeout);
    void fetch_remote_object_self_coding_with_slab_stripe_degraded(ec::stripe_id_t stripe_id, int idx,
            std::chrono::high_resolution_clock::time_point start, uint32_t remote_dereference_timeout, int failure_node_id);
#endif

};

#define DEBUG_OBJ_METADATA 0
void global_pointer_init(int thread_num);
void swap_in_init();
#if (DEBUG_OBJ_METADATA)
    extern pthread_spinlock_t reverse_pointer_map_lock;
    extern std::unordered_map<void*, RemotablePointer*> reverse_pointer_map;
    extern pthread_spinlock_t remote_reverse_pointer_map_lock;
    // Slab ID << 13 + Object Slot -> RemotablePointer *
    extern std::unordered_map<uint64_t, RemotablePointer*> remote_reverse_pointer_map;
#endif

extern bool set_hole_on_swapping;
extern volatile int pointer_exit_flag;
extern int RELEASE_SLAB_ON_SWAPPING;
extern int if_release_stripe;

} // namespace safe

#endif // REMOTABLE_POINTER_HH