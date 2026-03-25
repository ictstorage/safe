#ifndef PAGEMAP_HH
#define PAGEMAP_HH

#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/page.hh"
#include <cstdint>
#include <cstring>
#include <sys/types.h>

class PageMap {
public:
    PageMap(uint32_t first_level_bit, uint32_t second_level_bit, uint32_t find_limit)
        : first_level_bit(first_level_bit), second_level_bit(second_level_bit), find_limit(find_limit) {
        if (first_level_bit + second_level_bit + mm::page_shift_ != 48) {
            // common::error("PageMap: first_level_bit + second_level_bit + page_shift_ must be 48");
            if (mm::page_shift_ == 12) {
                first_level_bit = 20;
                second_level_bit = 16;
                common::info("Current span size : %d KiB", 1 << (mm::page_shift_ - 10));
            } else if (mm::page_shift_ == 11) {
                first_level_bit = 20;
                second_level_bit = 17;
                common::info("Current span size : %d KiB", 1 << (mm::page_shift_ - 10));
            } else {
                common::error("Unsupported span size, only support 2KiB, 4KiB and 8KiB");
                DEBUG_PANIC("Unsupported span size, only support 2KiB, 4KiB and 8KiB");
            }
            common::info(
                "PageMap: first_level_bit + second_level_bit + page_shift_ must be 48. Adjust default values."
            );
        }

        first_level_mask = (1 << first_level_bit) - 1;
        second_level_mask = (1 << second_level_bit) - 1;

        first_level_size = 1 << first_level_bit;
        second_level_size = 1 << second_level_bit;

        radix_tree_ = new uint64_t*[first_level_size];
        std::memset(radix_tree_, 0, first_level_size * sizeof(uint64_t*));
    }

    ~PageMap() {
        for (uint32_t i = 0; i < first_level_size; ++i) {
            delete[] radix_tree_[i];
        }
        delete[] radix_tree_;
    }

    // Insert a value into the PageMap
    void insert(uint64_t key, uint64_t value) {
        key = key >> mm::page_shift_;
        uint32_t first_level_index = (key >> second_level_bit) & first_level_mask;
        uint32_t second_level_index = key & second_level_mask;

        if (radix_tree_[first_level_index] == nullptr) {
            radix_tree_[first_level_index] = new uint64_t[second_level_size];
            std::memset(radix_tree_[first_level_index], 0, second_level_size * sizeof(uint64_t));
        }

        radix_tree_[first_level_index][second_level_index] = value;
    }

    // Retrieve a value from the PageMap
    bool get(uint64_t key, uint64_t &value) const {
        key = key >> mm::page_shift_;
        uint32_t first_level_index = (key >> second_level_bit) & first_level_mask;
        uint32_t second_level_index = key & second_level_mask;

        if (radix_tree_[first_level_index] == nullptr) {
            return false;
        }

        value = radix_tree_[first_level_index][second_level_index];
        return true;
    }

    bool remove(uint64_t key) {
        key = key >> mm::page_shift_;
        uint32_t first_level_index = (key >> second_level_bit) & first_level_mask;
        uint32_t second_level_index = key & second_level_mask;

        if (radix_tree_[first_level_index] == nullptr) {
            return false;
        }

        radix_tree_[first_level_index][second_level_index] = 0;
        return true;
    }
    bool find_left_neighborhood_with_limit(uint64_t key, uint64_t *neighborhood) const {
        key = key >> mm::page_shift_;
        uint32_t first_level_index = (key >> second_level_bit) & first_level_mask;
        uint32_t second_level_index = key & second_level_mask;
        uint32_t first_level_it = first_level_index;
        uint32_t second_level_it = second_level_index;

        if (radix_tree_[first_level_index] == nullptr) {
            return false;
        }

        if (second_level_index == 0) {
            return false;
        }
        second_level_it = second_level_index - 1;

        // Only search the second level find_limit_bit bits
        uint32_t find_bits = 0;
        for (int j = static_cast<int>(second_level_it); j >= 0; j --) {
            if (radix_tree_[first_level_index][j] != 0) {
                *neighborhood = radix_tree_[first_level_index][j];
                return true;
            }
            find_bits ++;
            if (find_bits > find_limit) {
                return false;
            }
        }

        return false;

    }
    // Find the neighborhood key in the PageMap
    bool find_left_neighborhood(uint64_t key, uint64_t *neighborhood) const {
        key = key >> mm::page_shift_;
        uint32_t first_level_index = (key >> second_level_bit) & first_level_mask;
        uint32_t second_level_index = key & second_level_mask;
        uint32_t first_level_it = first_level_index;
        uint32_t second_level_it = 0;

        if (radix_tree_[first_level_index] == nullptr) {
            return false;
        }

        if (second_level_index == 0) {
            first_level_it --;
            second_level_it = second_level_size - 1;
        } else {
            second_level_it = second_level_index - 1;
        }
        for (int i = static_cast<int>(first_level_it); i >= 0; i --) {
            if (radix_tree_[i] != nullptr) {
                for (int j = static_cast<int>(second_level_it); j >= 0; j --) {
                    if (radix_tree_[i][j] != 0) {
                        *neighborhood = radix_tree_[i][j];
                        return true;
                    }
                }
            }
            second_level_it = second_level_size - 1;
        }

        return false;
    }

    bool find_right_neighborhood_with_limit(uint64_t key, uint64_t *neighborhood) const {
        key = key >> mm::page_shift_;
        uint32_t first_level_index = (key >> second_level_bit) & first_level_mask;
        uint32_t second_level_index = key & second_level_mask;

        if (radix_tree_[first_level_index] == nullptr) {
            return false;
        }

        second_level_index ++;
        // Only search the second level find_limit_bit bits
        uint32_t find_bits = 0;
        for (uint32_t j = second_level_index; j < second_level_size; j ++) {
            if (radix_tree_[first_level_index][j] != 0) {
                *neighborhood = radix_tree_[first_level_index][j];
                return true;
            }
            find_bits ++;
            if (find_bits > find_limit) {
                return false;
            }
        }

        return false;
    }

    bool find_right_neighborhood(uint64_t key, uint64_t *neighborhood) const {
        key = key >> mm::page_shift_;
        uint32_t first_level_index = (key >> second_level_bit) & first_level_mask;
        uint32_t second_level_index = key & second_level_mask;

        if (radix_tree_[first_level_index] == nullptr) {
            return false;
        }

        second_level_index ++;
        for (uint32_t i = first_level_index; i < first_level_size; i ++) {
            if (radix_tree_[i] != nullptr) {
                for (uint32_t j = second_level_index; j < second_level_size; j ++) {
                    if (radix_tree_[i][j] != 0) {
                        *neighborhood = radix_tree_[i][j];
                        return true;
                    }
                }
            }
            second_level_index = 0;
        }

        return false;
    }

    uint64_t get_first_key() {
        for (uint32_t i = 0; i < first_level_size; i ++) {
            if (radix_tree_[i] != nullptr) {
                for (uint32_t j = 0; j < second_level_size; j ++) {
                    if (radix_tree_[i][j] != 0) {
                        uint64_t prefix = ((uint64_t)i << second_level_bit) | j;
                        return prefix << mm::page_shift_;
                    }
                }
            }
        }

        return 0;
    }

    uint64_t get_next_key(uint64_t key) {
        key = key >> mm::page_shift_;
        uint32_t first_level_index = (key >> second_level_bit) & first_level_mask;
        uint32_t second_level_index = key & second_level_mask;

        if (radix_tree_[first_level_index] == nullptr) {
            return 0;
        }

        second_level_index ++;
        for (uint32_t i = first_level_index; i < first_level_size; i ++) {
            if (radix_tree_[i] != nullptr) {
                for (uint32_t j = second_level_index; j < second_level_size; j ++) {
                    if (radix_tree_[i][j] != 0) {
                        uint64_t prefix = ((uint64_t)i << second_level_bit) | j;
                        return prefix << mm::page_shift_;
                    }
                }
            }
            second_level_index = 0;
        }

        return 0;
    }


private:
    uint32_t first_level_bit;
    uint32_t second_level_bit;
    uint64_t first_level_mask;
    uint64_t second_level_mask;
    uint32_t first_level_size;
    uint32_t second_level_size;
    uint64_t** radix_tree_;
    uint32_t find_limit;
};

#endif // PAGEMAP_HH