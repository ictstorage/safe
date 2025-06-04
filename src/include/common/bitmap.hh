#ifndef BITMAP_HH
#define BITMAP_HH

#include "common/macros.hh"
#include <cstdint>
#include <cstring>
#include <string>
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
        bitmap_[index / 64] |= (1ULL << (index % 64));
    }

    void clear(uint32_t index) {
        bitmap_[index / 64] &= ~(1ULL << (index % 64));
    }

    bool test(uint32_t index) {
        return bitmap_[index / 64] & (1ULL << (index % 64));
    }

    bool if_all_bits_clear() {
        for (int i = 0; i < size_ / 64 + 1; i++) {
            if (bitmap_[i] != 0) {
                return false;
            }
        }
        return true;
    }

    // Count the number of bits set to 1
    uint32_t count() {
        uint32_t count = 0;
        for (int i = 0; i < size_ / 64 + 1; i++) {
            count += __builtin_popcountll(bitmap_[i]);
        }
        return count;
    }

    std::string to_string() {
        std::string res;
        for (int i = 0; i < size_ / 64 + 1; i++) {
            // Use hex to represent 64 bits
            char buffer[17]; // 16位十六进制数字 + 1位结束符
            snprintf(buffer, sizeof(buffer), "%016llX", (unsigned long long)bitmap_[i]);
            res += std::string(buffer);

            res += " ";
        }
        return res;
    }
private:
    uint32_t size_;
    uint64_t *bitmap_;
};

} // namespace common

#endif // BITMAP_HH