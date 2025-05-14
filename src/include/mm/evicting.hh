#ifndef MM_EVICTING_HH
#define MM_EVICTING_HH

#include "common/macros.hh"
#include "mm/far_cache.hh"
#include "mm/slab.hh"
#include "mm/thread_slab_cache.hh"
#include "swap/ec_stripe.hh"
#include <sys/types.h>

namespace mm {


extern volatile int evicting_termination;

class Evicting {
public:
    Evicting(int max_batch_num_) {
        max_batch_num = max_batch_num_;
        cold_slabs_batch = new Slab*[max_batch_num];
    }
    ~Evicting();
    DISALLOW_COPY_AND_MOVE(Evicting);

    // Execute evicting
    static void evicting_execute(int min_evicting_size);

    static void terminate() {
        evicting_termination = 1;
    }
    // far cache
    FarCache *far_cache[ec::ec_m];

private:
    int evicting_one_size_class(int size_class);
    // Evict k cold slabs and encode them
    void evict_cold_slabs_set(Slab **slab, Slab **remote_slab, uint64_t *remote_slab_id);

    int evict_cold_slabs(int min_evicting_size_class);
    void evict_non_cold_slabs(int min_evicting_size_class);

    Slab **cold_slabs_batch;
    int max_batch_num;
    Slab *parity_slabs[ec::ec_p]; // Allocate parity slabs while initializing

};
#define BREAKDOWN_EVICTING 0
void global_init_evicting(int thread_num);
void dump_evicting_breakdown();
} // namespace mm

#endif // MM_EVICTING_HH