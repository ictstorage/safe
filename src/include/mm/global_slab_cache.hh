#ifndef GLOBAL_SLAB_CACHE_HH
#define GLOBAL_SLAB_CACHE_HH

#include "common/macros.hh"
namespace mm {

class GlobalSlabCache {
    friend class Filtering;
public:
    static GlobalSlabCache& instance() {
        static GlobalSlabCache cache;
        return cache;
    }

private:
    GlobalSlabCache() = default;
    ~GlobalSlabCache() = default;
    DISALLOW_COPY_AND_MOVE(GlobalSlabCache);
};

} // namespace mm

#endif