#include "swap/ec_stripe.hh"
#include "common/concurrent_map.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/normal_list.hh"
#include "mm/rm_cmpc.hh"
#include "mm/sizemap.hh"
#include <cstdint>
#include <cstdio>
#include <memory>
#include <pthread.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace ec {
unsigned char *encode_matrix = nullptr;
unsigned char *decode_matrix = nullptr;
unsigned char *invert_matrix = nullptr;
unsigned int decode_index[16] = {0};
unsigned char *g_tbls = nullptr;
unsigned char *g_de_tbls = nullptr;

std::atomic<uint64_t> stripe_id_counter{0};
common::ConcurrentMap<stripe_id_t, ObjectStripe *> stripe_map;

// List of slab stripes
std::unique_ptr<SlabStripeListsGeneric> slab_stripe_lists_;

void ec_init(int failure_node) {
    int nerrs, nsrcerrs;
    encode_matrix = new unsigned char[KMAX * MMAX];
    decode_matrix = new unsigned char[KMAX * MMAX];
    invert_matrix = new unsigned char[KMAX * KMAX];
    unsigned char src_in_err[TEST_SOURCES], src_err_list[TEST_SOURCES];
    g_tbls = new unsigned char[KMAX * KMAX];
    g_de_tbls = new unsigned char[KMAX * KMAX];

    gf_gen_cauchy1_matrix(encode_matrix, ec_m, ec_k);
    ec_init_tables(ec_k, ec_p, &encode_matrix[ec_k * ec_k], g_tbls);
    if (failure_node >= 0 && failure_node < ec_k) {
        memset(src_in_err, 0, TEST_SOURCES);
        gen_err_list(src_err_list, src_in_err, &nerrs, &nsrcerrs, ec_k, ec_m, failure_node);
        gf_gen_decode_matrix(encode_matrix, decode_matrix, invert_matrix, decode_index, src_err_list, src_in_err, nerrs, nsrcerrs, ec_k, ec_m);
        ec_init_tables(ec_k, nerrs, decode_matrix, g_de_tbls);
    }
    slab_stripe_lists_ = std::make_unique<SlabStripeListsLock>(mm::size_map.get_size_class_num());
}

stripe_id_t new_stripe_id() {
    return stripe_id_counter.fetch_add(1);
}

bool SlabStripePerfetMeshable(uint8_t stripe_1_holes, uint8_t stripe_2_holes) {
    DEBUG_ASSERT(stripe_1_holes > 0, "Stripe 1 holes should not be zero");
    DEBUG_ASSERT(stripe_2_holes > 0, "Stripe 1 holes should not be zero");
    DEBUG_ASSERT(stripe_1_holes < stripe_holes_mask, "Stripe 1 holes should not be 1111");
    DEBUG_ASSERT(stripe_2_holes < stripe_holes_mask, "Stripe 2 holes should not be 1111");

    return stripe_1_holes + stripe_2_holes == stripe_holes_mask;
}

SlabStripe::SlabStripe(int slab_num, mm::Slab **slabs) {
    if (slab_num != ec_m) {
        common::error("SlabStripe: slab_num should be equal to ec_m");
        DEBUG_PANIC("SlabStripe: slab_num should be equal to ec_m");
        exit(1);
    }
    stripe_id = new_stripe_id();
    for (int i = 0; i < ec_m; i++) {
        slabs_[i] = slabs[i];
    }
    // Insert to slab stripe list
    auto size_class = slabs[0]->get_size_class();
    stripe_holes.store(stripe_holes_mask); // Initially, all holes are available
}

void SlabStripeListsLock::statistics_stripe_holes(int size_class, uint64_t *data_amount, uint64_t *hole_amount, uint64_t *frag_amount, uint64_t *uncollected_amount, uint64_t *parity_amount) {
    if (size_class < 0 || size_class >= num_size_classes_) {
        common::error("SlabStripeLists: size_class out of range");
        DEBUG_PANIC("SlabStripeLists: size_class out of range");
        return;
    }
    *data_amount = 0;
    *hole_amount = 0;
    *frag_amount = 0;
    *uncollected_amount = 0;
    *parity_amount = 0;

    // Collect statistics about stripe holes
    auto &ss_list = sc_lists_[size_class];
    pthread_spin_lock(&ss_list.lock);
    if (ss_list.list.empty()) {
        // If the list is empty, we will return
        pthread_spin_unlock(&ss_list.lock);
        return;
    }

    auto head = ss_list.list.get_head();
    while (head != nullptr) {
        auto stripe = head->get_data();
        if (stripe == nullptr) {
            common::error("Stripe is null in statistics_stripe_holes");
            DEBUG_PANIC("Stripe is null in statistics_stripe_holes");
            pthread_spin_unlock(&ss_list.lock);
            return;
        }

        // Calculate the amount of data, holes, and fragmentation
        int using_slab = 0;
        for (int i = 0; i < ec_k; i++) {
            auto slab = stripe->get_slab(i);
            auto slot_ = mm::size_map.get_object_num_per_slab(size_class);
            auto available_slot = slab->get_available_slot_num();
            if (available_slot < slot_) {
                *frag_amount += available_slot * mm::size_map.class_to_size(size_class);
                *data_amount += (slot_ - available_slot) * mm::size_map.class_to_size(size_class);
                using_slab++;
            }
        }
        if (using_slab != 0) {
            *hole_amount += (ec_k - using_slab) * mm::size_map.class_to_size(size_class) * mm::size_map.get_object_num_per_slab(size_class);
            *parity_amount += ec_p * mm::size_map.class_to_size(size_class) * mm::size_map.get_object_num_per_slab(size_class);
        } else {
            *uncollected_amount += ec_m * mm::size_map.class_to_size(size_class) * mm::size_map.get_object_num_per_slab(size_class);
        }
        head = head->get_next();
    }
    pthread_spin_unlock(&ss_list.lock);
    common::info("Statistics for size class %d: Data Amount: %lu, Hole Amount: %lu, Fragmentation Amount: %lu, Uncollected Amount: %lu, Parity Amount: %lu",
                size_class, *data_amount, *hole_amount, *frag_amount, *uncollected_amount, *parity_amount);
}

ObjectStripe *object_stripe_find_and_remove(stripe_id_t stripe_id) {
    ObjectStripe *stripe = nullptr;
    auto res = stripe_map.obtain(stripe_id, stripe);
    return stripe;
}

ObjectStripe::ObjectStripe(int object_num, uint32_t *objects_offset, int parity_num, uint32_t *parity_offset, mm::Slab **slabs) {
    if (object_num != ec_k || parity_num != ec_p) {
        common::error("ObjectStripe: object_num should be equal to ec_k and parity_num should be equal to ec_p");
        DEBUG_PANIC("ObjectStripe: object_num should be equal to ec_k and parity_num should be equal to ec_p");
        exit(1);
    }
    stripe_id_ = new_stripe_id();
    stripe_map.insert(stripe_id_, this);
    for (int i = 0; i < ec_k; i++) {
        objects_offset_[i] = objects_offset[i];
        slabs_[i] = slabs[i];
    }

    for (int i = 0; i < ec_p; i++) {
        parity_offset_[i] = parity_offset[i];
        slabs_[i + ec_k] = slabs[i + ec_k];
    }
}

void SlabStripeListsLock::batch_remove_empty_stripes(int size_class, std::vector<SlabStripe*> &empty_stripes) {
    if (size_class < 0 || size_class >= num_size_classes_) {
        common::error("SlabStripeLists: size_class out of range");
        DEBUG_PANIC("SlabStripeLists: size_class out of range");
        return;
    }
    auto &ss_list = sc_lists_[size_class];
    (void)pthread_spin_lock(&ss_list.lock);
    if (ss_list.list.empty()) {
        // If the list is empty, we will return
        (void)pthread_spin_unlock(&ss_list.lock);
        return;
    }

    auto head = ss_list.list.get_head();
    int count = 0;
    while (head != nullptr) {
        auto stripe = head->get_data();
        if (stripe->get_holes() == 0) {
            // If the stripe is empty, we will remove it from the list
            auto next = head->get_next();
            ss_list.list.remove(head);
            ss_list.stripe_num--;
            empty_stripes.push_back(stripe);
            head = next;
        } else {
            head = head->get_next();
        }
        count++;
    }
    (void)pthread_spin_unlock(&ss_list.lock);
}

FIND_MESHABLE_STRIPE_RESULT SlabStripeListsLock::find_two_meshable_stripes(int size_class, SlabStripe **stripe1, SlabStripe **stripe2) {
    auto ret = FIND_MESHABLE_STRIPE_FAILED;
    *stripe1 = *stripe2 = nullptr;
    if (size_class < 0 || size_class >= num_size_classes_) {
        common::error("SlabStripeLists: size_class out of range");
        DEBUG_PANIC("SlabStripeLists: size_class out of range");
        return ret;
    }
    auto &ss_list = sc_lists_[size_class];
    (void)pthread_spin_lock(&ss_list.lock);
    int try_count = 0;
    // Every time begin a new scan, we will rotate the list (pop the head and tail of the list)
    // In order to search diffrent combinations of stripes
    if (ss_list.list.empty()) {
        // If the list is empty, we will return false
        ret = FIND_MESHABLE_STRIPE_FAILED;
        (void)pthread_spin_unlock(&ss_list.lock);
        return ret;
    }

    if (ss_list.stripe_num < 64) {
        // If the list has less than 2 stripes, we will return false
        ret = FIND_MESHABLE_STRIPE_FAILED;
        (void)pthread_spin_unlock(&ss_list.lock);
        return ret;
    }

    while (try_count < max_try_times) {
        // FIXME: release lock and re-acquire it every try
        try_count ++;
        // Rotate the list
        auto head = ss_list.list.pop_front();
        ss_list.list.push_back(head);

        // Get Head and Tail of the list
        // Try head and tail, if not meshable, try head->next and tail->prev
        // Until head->next == tail->prev or head == tail
        // If we find two meshable stripes, we will return them
        auto left_node = ss_list.list.get_head();
        auto right_node = ss_list.list.get_tail();
        while (left_node != right_node && left_node->get_prev() != right_node) {
            // If two stripes are meshable
            auto holes1 = left_node->get_data()->get_holes();
            auto holes2 = right_node->get_data()->get_holes();
            if (holes1 == 0 || holes2 == 0) {
                ret = FIND_EMPTY_STRIPE;
                if (holes1 == 0) {
                    *stripe1 = left_node->get_data();
                    ss_list.list.remove(left_node);
                    ss_list.stripe_num--;
                }

                if (holes2 == 0) {
                    *stripe2 = right_node->get_data();
                    ss_list.list.remove(right_node);
                    ss_list.stripe_num--;
                }
                break;
            } else if (holes1 != stripe_holes_mask && holes2 != stripe_holes_mask) {
                // Check if the two stripes are meshable
                if (SlabStripePerfetMeshable(holes1, holes2)) {
                    *stripe1 = left_node->get_data();
                    *stripe2 = right_node->get_data();
                    ret = FIND_MESHABLE_STRIPE_SUCCESS;
                    // Remove the two stripes from the list
                    ss_list.list.remove(left_node);
                    ss_list.list.remove(right_node);
                    ss_list.stripe_num -= 2;
                    break;
                }
            }

            left_node = left_node->get_next();
            right_node = right_node->get_prev();
        }

        if (ret == FIND_MESHABLE_STRIPE_SUCCESS || ret == FIND_EMPTY_STRIPE) {
            break;
        }
    }

    (void)pthread_spin_unlock(&ss_list.lock);
    return ret;
};

// SlabStripeListsLockFree::SlabStripeListsLockFree(int num_size_classes) {
//     if (num_size_classes <= 0) {
//         common::error("SlabStripeListsLockFree: num_size_classes should be greater than 0");
//         DEBUG_PANIC("SlabStripeListsLockFree: num_size_classes should be greater than 0");
//         return;
//     }

//     if (num_size_classes > mm::size_map.get_size_class_num()) {
//         common::error("SlabStripeListsLockFree: num_size_classes should be less than or equal to size class number");
//         DEBUG_PANIC("SlabStripeListsLockFree: num_size_classes should be less than or equal to size class number");
//         return;
//     }

//     num_size_classes_ = num_size_classes;
//     sc_lists_.resize(num_size_classes);
// }

// SlabStripeListsLockFree::~SlabStripeListsLockFree() {
//     for (auto &list : sc_lists_) {
//         pthread_spin_destroy(&list._scan_lock_try);
//     }
// }

// // Insert the stripe into front of the current using list
// void SlabStripeListsLockFree::add_new_stripe(int size_class, SlabStripe* stripe) {
//     if (size_class < 0 || size_class >= sc_lists_.size()) {
//         common::error("SlabStripeLists: size_class out of range");
//         DEBUG_PANIC("SlabStripeLists: size_class out of range");
//         return;
//     }
//     auto cur_using_list = sc_lists_[size_class]._using_list.load();
//     if (cur_using_list != &sc_lists_[size_class]._list_1 && cur_using_list != &sc_lists_[size_class]._list_2) {
//         common::error("SlabStripeLists: using list is not list_1 or list_2");
//         DEBUG_PANIC("SlabStripeLists: using list is not list_1 or list_2");
//         return;
//     }

//     pthread_spin_lock(&cur_using_list->lock);
//     cur_using_list->list.insert_head(stripe);
//     pthread_spin_unlock(&cur_using_list->lock);
// }


// bool SlabStripeListsLockFree::lock_current_size_class(int size_class) {
//     if (size_class < 0 || size_class >= sc_lists_.size()) {
//         common::error("SlabStripeLists: size_class out of range");
//         DEBUG_PANIC("SlabStripeLists: size_class out of range");
//         return false;
//     }
//     auto try_ret = pthread_spin_trylock(&sc_lists_[size_class]._scan_lock_try);
//     // If the lock is already held, we will return false
//     if (try_ret != 0) {
//         // Lock is already held, return false
//         return false;
//     }
//     // Lock is acquired successfully
//     auto cur_using_list = sc_lists_[size_class]._using_list.load();
//     // Get another list pointer
//     auto cur_scan_list = (cur_using_list == &sc_lists_[size_class]._list_1) ?
//         &sc_lists_[size_class]._list_2 : &sc_lists_[size_class]._list_1;
//     // Swap the using list and scan list
//     sc_lists_[size_class]._scan_list.store(cur_using_list);
//     sc_lists_[size_class]._using_list.store(cur_scan_list);
//     // Wait threads interacting with the cur using list to finish
//     pthread_spin_lock(&cur_using_list->lock);
//     pthread_spin_unlock(&cur_using_list->lock);
//     // Now the scan list is ready to be scanned
//     // Other threads should could not see the scan list
//     return true;
// }

// void SlabStripeListsLockFree::unlock_current_size_class(int size_class) {
//     if (size_class < 0 || size_class >= sc_lists_.size()) {
//         common::error("SlabStripeLists: size_class out of range");
//         DEBUG_PANIC("SlabStripeLists: size_class out of range");
//         return;
//     }
//     pthread_spin_unlock(&sc_lists_[size_class]._scan_lock_try);
// }

// bool SlabStripeListsLockFree::find_two_meshable_stripes(int size_class, SlabStripe** stripe1, SlabStripe** stripe2) {
//     if (size_class < 0 || size_class >= sc_lists_.size()) {
//         common::error("SlabStripeLists: size_class out of range");
//         DEBUG_PANIC("SlabStripeLists: size_class out of range");
//         return false;
//     }
//     // TODO: Implement the logic to find two meshable stripes
//     return false;
// }

} // namespace ec