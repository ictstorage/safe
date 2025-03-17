#include "mm/evicting.hh"
#include "mm/global_slab_cache.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include "mm/mm.hh"

namespace mm {

thread_local Evicting *evicting_instance = nullptr;
volatile int evicting_termination = 0;

void Evicting::evicting_execute() {
    int max_batch_num_ = 256;
    evicting_instance = new Evicting(max_batch_num_);

    while (!evicting_termination) {
        // Iterate all size classes from large to small
        for (int i = size_map.get_size_class_num() - 1; i >= 0; i--) {
            evicting_instance->evicting_one_size_class(i);
            if (evicting_termination) {return;}
        }
    }

}

/*
    1. Find one cold slab from the global slab list
    2. Evict cold slab to remote node
    3. Update RemotablePointers
    4. Return the slab to pageheap
*/
void Evicting::evicting_one_size_class(int size_class) {
    // Find one cold slab from the global slab list
    while (!evicting_termination) {
        int batch_num = 0;
        uint32_t cold_slab_search_timeout = 10; // 10 us TODO: test for a great parameter.
        bool found = global_slab_cache.search_cold_small_object_slab_batch(size_class,
             max_batch_num, cold_slabs_batch, &batch_num, cold_slab_search_timeout);
        if (!found) {
            return;
        }


        for (int i = 0; i < batch_num; i++) {
            // Allocate a remote slab
            // TODO: Add other remote nodes
            auto remote_slab = r_pageheaps[0]->allocate_slab(cold_slabs_batch[i]->get_num_pages());
            if (remote_slab == nullptr) {
                common::error("Failed to allocate remote slab");
                return;
            }
            remote_slab->set_size_class(size_class);

            // Evict cold slab to remote node
            evict_cold_slab(cold_slabs_batch[i], remote_slab);
            // Return the slab to pageheap
            l_pageheap->release_slab(cold_slabs_batch[i]);
            if (evicting_termination) {return;}
        }
    }
}

void Evicting::evict_cold_slab(Slab *slab, Slab *remote_slab) {
    // Evict cold slab to remote node
}


}