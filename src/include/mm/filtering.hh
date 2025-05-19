#ifndef MM_FILTERING_HH
#define MM_FILTERING_HH

#include "mm/global_slab_cache.hh"
#include "mm/slab.hh"
#include <cstdint>
#include <vector>
#include "mm/mm.hh"
#include "mm/thread_slab_cache.hh"

namespace mm {

extern volatile int filtering_termination;

class Filtering {
public:
    Filtering(uint64_t interval_us) {
        interval_us_ = interval_us;
        hot_buffer_.resize(size_map.get_size_class_num());
        cold_buffer_.resize(size_map.get_size_class_num());
        hot_buffer_next_pos_.resize(size_map.get_size_class_num());
        cold_buffer_next_pos_.resize(size_map.get_size_class_num());

        for (int i = 0; i < size_map.get_size_class_num(); i++) {
            hot_buffer_[i] = nullptr;
            cold_buffer_[i] = nullptr;
            hot_buffer_next_pos_[i] = 0;
            cold_buffer_next_pos_[i] = 0;
        }
    }
    Filtering() = delete;
    DISALLOW_COPY_AND_MOVE(Filtering);
    ~Filtering();

    // Execute filtering
    static void filtering_execute(uint64_t interval_us, int min_evicting_size);
    static void terminate() {
        filtering_termination = 1;
    }

private:
    // Thread local buffer for filtering threads
    std::vector<Slab *> hot_buffer_;
    std::vector<Slab *> cold_buffer_;
    std::vector<uint32_t>hot_buffer_next_pos_;
    std::vector<uint32_t>cold_buffer_next_pos_;

    // 10ms interval
    uint32_t interval_us_;

    uint32_t buffer_allocation_timeout = 5000; // 1000 ms

    void filtering_one_size_class(int size_class, bool cold);
};

} // namespace mm

#endif // MM_FILTERING_HH