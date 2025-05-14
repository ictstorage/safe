#ifndef FAR_CACHE_HH
#define FAR_CACHE_HH

#include "common/macros.hh"
#include "common/normal_list.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "mm/slab.hh"
#include <cstdint>
#include <vector>

namespace mm {

// Thread safe slab cache for remote pageheap
class FarCache {
public:
    FarCache() = delete;
    FarCache(uint32_t size_class_num, PageHeap *pageheap,
                    // uint64_t max_cache_size_per_size_class = 256 * KiB)
                    uint64_t max_cache_size_per_size_class = 1 * MiB)
                    : size_class_num_(size_class_num),
                      ordered_slab_lists_(size_class_num),
                      batch_size_(size_class_num),
                      pageheap_(pageheap)
    {
        for (uint32_t i = 0; i < size_class_num; i++) {
            batch_size_[i] = 1;
        }

        auto max_pages_num_per_size_class = max_cache_size_per_size_class / mm::page_size_;
        for (uint32_t i = 0; i < size_class_num; i++) {
            max_slab_num_per_size_class_.push_back(max_pages_num_per_size_class / size_map.class_to_pages(i));
        }
    }
    ~FarCache() {
        // Not implemented yet
    }

    DISALLOW_COPY_AND_MOVE(FarCache);

    Slab *allocate_slab(uint32_t size_class) {
        // if free slabs in cache empty, allocate from pageheap
        if (ordered_slab_lists_[size_class].empty()) {
            // Batch allocate slabs from pageheap
            if (batch_size_[size_class] < max_slab_num_per_size_class_[size_class]) {
                batch_size_[size_class]++;
            }
            // Batch allocate new slabs from pageheap
            uint32_t got = 0;
            uint32_t slab_need = batch_size_[size_class];
            Slab *slabs[slab_need];
            memset(slabs, 0, sizeof(Slab*) * slab_need);

            pageheap_->batch_allocate_small_slabs(slab_need, mm::size_map.class_to_pages(size_class), &got, slabs);
            if (got == 0) {
                return nullptr;
            }
            for (uint32_t i = 0; i < got - 1; i++) {
                slabs[i]->set_size_class(size_class);
                ordered_slab_lists_[size_class].push_back(slabs[i]);
            }
            auto ret_slab = slabs[got - 1];
            ret_slab->set_size_class(size_class);
            return ret_slab;
        }

        // pop slab from the list
        auto slab = ordered_slab_lists_[size_class].pop_front();
        return slab;
    }

private:

    // small slab lists
    const uint32_t size_class_num_;
    std::vector<common::LinkedList<Slab*>> ordered_slab_lists_;
    std::vector<uint32_t> batch_size_;
    std::vector<int> max_slab_num_per_size_class_;
    PageHeap *pageheap_;
};

} // namespace mm

#endif // SLABCACHE_HH