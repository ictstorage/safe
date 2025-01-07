#ifndef SLAB_HH
#define SLAB_HH

#include <cstddef>
#include <cstdint>
#include "common/bitmap.hh"
#include "common/debug_assert.hh"
#include "common/macros.hh"
#include "mm/mm.hh"
#include "mm/sizemap.hh"

namespace mm {

enum SlabStatus {
    FREE,
    THREAD_LOCAL,
    CENTRAL_CACHE
};

class Slab {
public:
    Slab(void *addr, size_t size) : start_addr(addr), num_pages(size) {
        stat = SlabStatus::FREE;
        bitmap = nullptr;
    }
    ~Slab() {
        if (bitmap != nullptr) {
            delete bitmap;
        }
    }
    DISALLOW_COPY_AND_MOVE(Slab);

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
    void set_stat(SlabStatus s) {
        DEBUG_ASSERT(stat != s, "Slab status is already set");
        stat = s;
        if (s == SlabStatus::FREE) {
            if (bitmap != nullptr) {
                delete bitmap;
            }
            bitmap = nullptr;
        }
    }

    void set_size_class(uint32_t size_class) {
        size_class_ = size_class;
        if (bitmap != nullptr) {
            delete bitmap;
        }
        bitmap = new common::BitMap(num_pages * page_size_ / size_map.class_to_size(size_class));
    }

    void mark_slot(uint32_t slot_idx) {
        bitmap->set(slot_idx);
    }

    void clear_slot(uint32_t slot_idx) {
        bitmap->clear(slot_idx);
    }
private:
    void *start_addr;
    uint32_t num_pages;
    volatile SlabStatus stat;
    uint32_t size_class_;
    common::BitMap *bitmap;
};

class SlabComparatorWithSize {
public:
    bool operator()(const Slab* lhs, const Slab* rhs) const {
        return lhs->get_num_pages() < rhs->get_num_pages();
    }
};

} // namespace mm

#endif // SLAB_HH