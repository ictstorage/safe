#ifndef BITMAP_HH
#define BITMAP_HH

#include "common/macros.hh"
#include <cstdint>
#include <cstring>
namespace common {

class BitMap {
public:
    BitMap() = delete;
    BitMap(uint32_t size) : size_(size) {
        bitmap_ = new uint64_t[size_ / 64 + 1];
        memset(bitmap_, 0, sizeof(uint64_t) * (size_ / 64 + 1));
    }
    ~BitMap() {
        delete[] bitmap_;
    }
    DISALLOW_COPY_AND_MOVE(BitMap);

    void set(uint32_t index) {
        bitmap_[index / 64] |= (1 << (index % 64));
    }

    void clear(uint32_t index) {
        bitmap_[index / 64] &= ~(1 << (index % 64));
    }

    bool test(uint32_t index) {
        return bitmap_[index / 64] & (1 << (index % 64));
    }

private:
    uint32_t size_;
    uint64_t *bitmap_;
};

} // namespace common

#endif // BITMAP_HH