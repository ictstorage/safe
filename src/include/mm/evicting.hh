#ifndef MM_EVICTING_HH
#define MM_EVICTING_HH

#include "common/macros.hh"
#include "mm/far_cache.hh"
#include "mm/slab.hh"
#include "mm/thread_slab_cache.hh"
#include "swap/ec_stripe.hh"
#include <climits>
#include <sys/types.h>

namespace mm {


extern volatile int evicting_termination;
// object size < border - cross-coding
// object size >= border - self-coding
void evict_config(int border_size, int min_evicting_size_class);


extern int if_use_sc_async;
extern int if_non_ft;
extern int if_rep;

class Evicting {
public:
    Evicting(int max_batch_num_) {
        max_batch_num = max_batch_num_;
        cold_slabs_batch = new Slab*[max_batch_num];
    }
    ~Evicting();
    DISALLOW_COPY_AND_MOVE(Evicting);

    // Execute evicting
    static void evicting_execute();

    static void terminate() {
        evicting_termination = 1;
    }
    // far cache
    FarCache *far_cache[ec::ec_m];
    void wait_all_reqs_complete();

private:
    int evicting_one_size_class(int size_class);
    // Evict k cold slabs and encode them
    void evict_cold_slabs_set(Slab **slab, Slab **remote_slab, uint64_t *remote_slab_id);

    int evict_cold_slabs(int min_evicting_size_class);
    void evict_non_cold_slabs(int min_evicting_size_class);
    void cross_coding(Slab **slabs, int slab_num);
    void self_coding_sync(Slab *slab);
    void self_coding_sync_2(Slab *slab, Slab **remote_slabs, uint64_t *remote_slab_id,
        int start_slot_idx, ec::stripe_id_t stripe_id, ec::SlabStripe *stripe);
    void self_coding_async(Slab *slab, Slab **remote_slabs, uint64_t *remote_slab_id,
        int start_slot_idx, ec::stripe_id_t stripe_id, ec::SlabStripe *stripe);
    void cross_coding_async(Slab **local_slabs, int slab_num);
    void self_coding_poll_cq();
    void cross_coding_poll_cq();
    void non_ft_poll_cq();
    void self_coding_multi_slabs_async(std::vector<Slab *> &slabs);
    void non_ft_evict(Slab **local_slabs, int slab_num);
    void rep3_evict(Slab **local_slabs);
    void non_ft_evict_async(Slab **local_slabs, int slab_num);

    Slab **cold_slabs_batch;
    int max_batch_num;
    Slab *parity_slabs[ec::ec_p]; // Allocate parity slabs while initializing

};
#define BREAKDOWN_EVICTING 0
extern int max_on_flight_reqs;
void global_init_evicting(int thread_num, int min_evicting_size, int border_size);
void dump_evicting_breakdown();
void wait_all_evicting_reqs_complete();
} // namespace mm

#endif // MM_EVICTING_HH