#ifndef REMOTABLE_POINTER_HH
#define REMOTABLE_POINTER_HH

#include "common/macros.hh"
#include <atomic>
#include <cstdint>
#include <pthread.h>
#include <sys/types.h>
#include <unordered_map>

namespace safe {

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
        return pointer_.compare_exchange_weak(old_value, new_value);
    }

    // Local RemotablePointer format:
    // | Present | Access | Moving | Evicting | ...    | Hotness | Object Address |
    // | 1 bit   | 1 bit  | 1 bit  | 1 bit    | 4 bits | 8 bits  | 48 bits        |

    // Remote RemotablePointer format:
    // | Present | Access | ...   | Object Slot | Slab ID |
    // | 1 bit   | 1 bit  | 1 bit | 13 bits     | 48 bits |

    constexpr static uint64_t present_mask = (1ULL << 63);
    constexpr static uint64_t access_mask = (1ULL << 62);
    constexpr static uint64_t moving_mask = (1ULL << 61);
    constexpr static uint64_t evicting_mask = (1ULL << 60);
    constexpr static uint64_t address_mask = ((1ULL << 48) - 1);
    constexpr static uint64_t hotness_shift = 48;

    static uint64_t address_prefix;

    static inline char get_hotness_byte(uint64_t p) {
        return (p >> hotness_shift) & 0xFF;
    }

    static inline uint64_t set_hotness_byte(uint64_t p, char h) {
        uint64_t _h = h;
        return (p & ~(0xFFULL << hotness_shift)) | (_h << hotness_shift);
    }

private:
    std::atomic<uint64_t> pointer_;
    // Should get from slab metadata, store in here for simplicity.
    uint32_t size_class_;
    // Free object by deconstructing RemotablePointer.
    void free();

};

extern pthread_spinlock_t reverse_pointer_map_lock;
extern std::unordered_map<void*, RemotablePointer*> reverse_pointer_map;
void reverse_pointer_map_init();

} // namespace safe

#endif // REMOTABLE_POINTER_HH