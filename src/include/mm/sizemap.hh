#ifndef SIZEMAP_HH
#define SIZEMAP_HH

#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/page.hh"
#include <cstdint>
#include <vector>

namespace mm {

// This size includes the size of the object meta data
// Need to add sizeof(ObjectMeta) to the size of the object
// to get the actual size of the object

// Small Object: 16B - 256KB
// Mid Object: 256KB - 1MB
// For small object, the slab may contain multiple objects.
// For mid object, the slab contains only one object.
// We don't support large object allocation for now.
class SizeMap {
public:
    SizeMap() {
        size_class_num_ = 0;
        // fisrt size class is 16 bytes
        size_class_to_size_.push_back(16);
        size_class_num_++;

        for (int i = 1; i < 8; i++) {
            size_class_to_size_.push_back(size_class_to_size_[i - 1] + 16);
            size_class_num_++;
        }

        for (int i = 8; ; i++) {
            auto step = size_class_to_size_[i - 1] / 8;
            // Align step to the power of two, rounding down
            step = 1 << (31 - __builtin_clz(step));
            size_class_to_size_.push_back(size_class_to_size_[i - 1] + step);
            size_class_num_++;
            if (size_class_to_size_[i] >= max_small_object_size_) {
                break;
            }
        }

        for (int i = 0; i < size_class_num_; i++) {
            int pages = 1;
            while (pages * mm::page_size_ < size_class_to_size_[i] || ((pages * mm::page_size_) % size_class_to_size_[i] > 1 * KiB)) {
                pages++;
            }
            size_class_to_pages_.push_back(pages);
        }

        // Merge size class
        for (int i = 1; i < size_class_num_; i++) {
            auto num0 = size_class_to_pages_[i - 1] * mm::page_size_ / size_class_to_size_[i - 1];
            auto num1 = size_class_to_pages_[i] * mm::page_size_ / size_class_to_size_[i];
            if (size_class_to_pages_[i] == size_class_to_pages_[i - 1] && num0 == num1) {
                // Merge size class i - 1 to i
                size_class_to_size_.erase(size_class_to_size_.begin() + i - 1);
                size_class_to_pages_.erase(size_class_to_pages_.begin() + i - 1);
                size_class_num_--;
                i--;
            }
        }

        for (int i = 0, s_ = 0; i < size_class_num_; i ++) {
            for (int j = s_; j <= size_class_to_size_[i] / 8; j++) {
                size_to_size_class_[j] = i;
            }
            s_ = size_class_to_size_[i] / 8 + 1;
        }

        // for (int i = 0; i < size_class_num_; i ++) {
        //     common::info("sc: %d, size: %d, num_pages_per_slab: %d\n", i, size_class_to_size_[i], size_class_to_pages_[i]);
        // }
    };
    ~SizeMap() {};

    int get_size_class_num() const {
        return size_class_num_;
    };
    int get_size_class(uint32_t size) const {
        DEBUG_ASSERT(size <= max_small_object_size_, "Mid object should not call this function");
        return size_to_size_class_[(size + 7) / 8];
    };

    int class_to_size(int size_class) const {
        return size_class_to_size_[size_class];
    };

    int get_object_num_per_slab(int size_class) const {
        return size_class_to_pages_[size_class] * mm::page_size_ / size_class_to_size_[size_class];
    };
    int class_to_pages(int size_class) const {
        return size_class_to_pages_[size_class];
    };

    int get_max_mid_object_size() const {
        return max_mid_object_size_;
    };

private:
    static const int max_small_object_size_ = 256 * KiB;
    static const int max_mid_object_size_ = 1 * MiB;
    int size_class_num_ = 0;
    // Every 8 bytes
    char size_to_size_class_[max_small_object_size_ / 8];
    std::vector<int> size_class_to_size_;
    std::vector<int> size_class_to_pages_;

};

extern const SizeMap size_map;

} // namespace mm

#endif // SIZEMAP_HH