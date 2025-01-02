#ifndef SLAB_HH
#define SLAB_HH

#include <cstddef>
#include <cstdint>
#include "common/macros.hh"

namespace mm {

enum SlabStatus {
    FREE,
    THREAD_LOCAL,
    CENTRAL_CACHE
};

class Slab {
public:
    Slab(void* addr, size_t size) : start_addr(addr), num_pages(size) {
        stat = SlabStatus::FREE;
    }
    ~Slab() {}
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

private:
    void* start_addr;
    uint32_t num_pages;
    SlabStatus stat;
};

class SlabComparatorWithSize {
public:
    bool operator()(const Slab* lhs, const Slab* rhs) const {
        return lhs->get_num_pages() < rhs->get_num_pages();
    }
};

} // namespace mm

#endif // SLAB_HH