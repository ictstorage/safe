#pragma once

#include "common/normal_list.hh"
#include "mm/global_slab_cache.hh"
#include "mm/slab.hh"
#include <cstdint>
#include <vector>
namespace mm {
class Filtering;

class Filtering {
public:
    Filtering(uint64_t interval_us) {
        interval_us_ = interval_us;
        hot_buffer_.resize(size_map.get_size_class_num());
        cold_buffer_.resize(size_map.get_size_class_num());
    }
    Filtering() = delete;
    DISALLOW_COPY_AND_MOVE(Filtering);
    ~Filtering();

    // Execute filtering
    static void filtering_execute(uint64_t interval_us);

private:
    // Thread local buffer for filtering threads
    std::vector<common::LinkedList<Slab *>> hot_buffer_;
    std::vector<common::LinkedList<Slab *>> cold_buffer_;

    // 10ms interval
    uint32_t interval_us_;
};

} // namespace mm