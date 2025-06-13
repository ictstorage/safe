#include "mm/rm_cmpc.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/pageheap.hh"
#include "mm/sizemap.hh"
#include "mm/mm.hh"
#include "swap/ec_stripe.hh"

namespace mm {

/* Global variables */

/* Thread local variables */
thread_local RemoteMemoryCompaction *remote_memory_compaction_instance = nullptr;


RemoteMemoryCompaction::RemoteMemoryCompaction(PageHeap **remote_pageheaps) {
    DEBUG_ASSERT(remote_pageheaps, "Remote page heaps should not be null");
    for (int i = 0; i < ec::ec_m; i++) {
	    DEBUG_ASSERT(remote_pageheaps[i], "Remote page heap should not be null");
        remote_pageheaps_.push_back(remote_pageheaps[i]);
    }
}
RemoteMemoryCompaction::~RemoteMemoryCompaction() {
}

void RemoteMemoryCompaction::remote_memory_compaction_execute(PageHeap **remote_pageheaps) {
    remote_memory_compaction_instance = new RemoteMemoryCompaction(remote_pageheaps);
    int size_class_num = mm::size_map.get_size_class_num();
    while (true) {
        for (int i = 0; i < size_class_num; i++) {
            auto compacted_data_amount = remote_memory_compaction_instance->remote_memory_compact(i);
        }
    }
}

void RemoteMemoryCompaction::release_stripe_directly(ec::SlabStripe *stripe) {
    // Assert that the stripe is empty
    DEBUG_ASSERT(stripe, "Stripe should not be null");
    DEBUG_ASSERT(stripe->get_holes() == 0, "Stripe should be empty before releasing");
    for (int i = 0; i < ec::ec_m; i++) {
        auto slab = stripe->get_slab(i);
        DEBUG_ASSERT(slab != nullptr, "Slab should not be null in stripe");
        // Release the slab directly
        int node_id = slab->get_node_id();
        DEBUG_ASSERT(node_id >= 0 && node_id < ec::ec_m, "Node ID should be valid");
        remote_pageheaps_[node_id]->release_slab(slab);
    }
    delete stripe; // Delete the stripe object
}

void calc_delta_local(Slab *valid_slab, Slab *hole_slab, void *delata_buffer) {
    // TODO: Implement this function to calculate the delta data between main_slab and other_slab
    common::info("Calculating delta data between main slab and other slab");
}

void update_parity() {return;} // TODO: Implement this function to update parity slabs

uint64_t RemoteMemoryCompaction::remote_memory_compact(int size_class) {
    // Step 0: Lock using size_class stripe list, switch to stand-by stripe list
    if(!ec::slab_stripe_lists_->lock_current_size_class(size_class)) {
        return 0; // Return 0 if failed to lock
    }

    while (true) {
        // Step 1: Get compactable stripes
        ec::SlabStripe *stripes[2] = {nullptr, nullptr};
        auto find_res = ec::slab_stripe_lists_->find_two_meshable_stripes(size_class, &stripes[0], &stripes[1]);
        if (find_res == ec::FIND_MESHABLE_STRIPE_FAILED) {
            // No more meshable stripes, break the loop
            break;
        } else if (find_res == ec::FIND_EMPTY_STRIPE) {
            // Release slabs in stripes directly
            for (auto stripe : stripes) {
                if (stripe != nullptr) {
                    // Release the stripe directly
                    release_stripe_directly(stripe);
                }
            }
            continue;
        }
        // common::info("Found two meshable stripes, stripe1: %lu, hole1: %d, stripe2: %lu, hole2: %d",
        //                 stripes[0]->get_stripe_id(),
        //                 stripes[0]->get_holes(),
        //                 stripes[1]->get_stripe_id(),
        //                 stripes[1]->get_holes());
        DEBUG_ASSERT(find_res == ec::FIND_MESHABLE_STRIPE_SUCCESS, "Find meshable stripe should be successful");
        uint8_t holes[2] = {stripes[0]->get_holes(), stripes[1]->get_holes()};
        int holes_num[2] = {__builtin_popcount(holes[0]), __builtin_popcount(holes[1])};
        if (holes[0] + holes[1] != ec::stripe_holes_mask) {
            // May be one slabs in stripe be swapped in
            common::info("Holes in stripes are not 1111, holes: %d, %d", holes[0], holes[1]);
        }
        // Use stripe with less holes as main stripe
        // We will calculate the delta between the holes on main stripe and valid data on other stripe
        int main_stripe = (holes_num[0] < holes_num[1]) ? 0 : 1;

        // Step 2: Get delta data
        Slab *valid_slabs[ec::ec_m];
        Slab *hole_slabs[ec::ec_m];
        for (int i = 0; i < ec::ec_k; i++) {
            auto main_slab = stripes[main_stripe]->get_slab(i);
            auto other_slab = stripes[1 - main_stripe]->get_slab(i);
            DEBUG_ASSERT(main_slab != nullptr && other_slab != nullptr, "Main slab and other slab should not be null");
            if (holes[main_stripe] & (1 << i)) {
                valid_slabs[i] = main_slab; // This slab is not hole in main stripe, use it directly
                hole_slabs[i] = other_slab;
            } else {
                hole_slabs[i] = main_slab;
                valid_slabs[i] = other_slab;
                // Calculate delta data between main slab and other slab
                void *delta_buffer = nullptr; // Allocate delta buffer
                // calc_delta_local(other_slab, main_slab, delta_buffer);
            }
        }
        for (int i = 0; i < ec::ec_p; i++) {
            valid_slabs[i + ec::ec_k] = stripes[main_stripe]->get_slab(i + ec::ec_k);
            hole_slabs[i + ec::ec_k] = stripes[1 - main_stripe]->get_slab(i + ec::ec_k);
        }

        // Step 3: Calculate new parity and update parity slabs
        // TODO: Implement this function to calculate new parity slabs

        // Step 4: Update metadata in slab and stripe
        // Create a new stripe with updated slabs
        auto new_stripe = new ec::SlabStripe(ec::ec_m, valid_slabs); // Allocate new stripe
        for (int i = 0; i < ec::ec_m; i++) {
            valid_slabs[i]->set_stripe(reinterpret_cast<uint64_t *>(new_stripe));
        }
        // Recheck the holes in new stripe
        for (int i = 0; i < ec::ec_m; i++) {
            if (valid_slabs[i]->is_empty()) {
                DEBUG_ASSERT(i < ec::ec_k, "Valid slab should be in data slabs");
                common::info("Valid slab %d is empty, corner case", i);
                new_stripe->set_stripe_holes(i);
            }
        }
        ec::slab_stripe_lists_->add_new_stripe(size_class, new_stripe);

        // Step 5: Release old slabs and old stripes
        for (int i = 0; i < ec::ec_m; i++) {
            // Release the old slab
            remote_pageheaps_[hole_slabs[i]->get_node_id()]->release_slab(hole_slabs[i]);
        }

        for (auto stripe : stripes) {
            // Release the old stripe directly
            delete stripe;
        }
    }
    ec::slab_stripe_lists_->unlock_current_size_class(size_class);
    return 0;
}
} // namespace mm
