#include "swap/ec_stripe.hh"
#include "api/pointer.hh"
#include "common/concurrent_map.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/normal_list.hh"
#include "mm/rm_cmpc.hh"
#include "mm/sizemap.hh"
#include <atomic>
#include <cinttypes>
#include <climits>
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
common::ConcurrentMap<stripe_id_t, SlabStripe *> slab_stripe_map;

std::atomic<uint64_t> add_stripe_amount{0};
std::atomic<uint64_t> remove_stripe_amount{0};
uint64_t get_add_stripe_amount() {
    return add_stripe_amount.load();
}
uint64_t get_remove_stripe_amount() {
    return remove_stripe_amount.load();
}
// List of slab stripes
int min_sc_size_class = INT_MAX;
std::unique_ptr<SlabStripeListsGeneric> slab_stripe_lists_cc_;
std::unique_ptr<SlabStripeListsGeneric> slab_stripe_lists_sc_;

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
    slab_stripe_lists_cc_ = std::make_unique<SlabStripeListsFineLock>(mm::size_map.get_size_class_num());
    slab_stripe_lists_sc_ = std::make_unique<SlabStripeListsFineLock>(mm::size_map.get_size_class_num());
}

stripe_id_t new_stripe_id() {
    return stripe_id_counter.fetch_add(1);
}

std::atomic<uint64_t>debug_stripe_data_amout{0};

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
    // common::info("SlabStripe: Created stripe with ID %lu, %p, %p, %p, %p, %p, %p",
    //              stripe_id, slabs_[0], slabs_[1], slabs_[2], slabs_[3], slabs_[4], slabs_[5]);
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
            // If hole in here, we will count it as a hole
            // If it's hole, access slab is ilegal
            if ((stripe->get_holes() & (1 << i)) == 0) {
                // This slab is a hole, we will not count it
                continue;
            }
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

SlabStripe *slab_stripe_find(stripe_id_t stripe_id) {
    SlabStripe *stripe = nullptr;
    auto res = slab_stripe_map.find(stripe_id, stripe);
    if (res == false) {
        common::error("Failed to find slab stripe with ID %lu", stripe_id);
        DEBUG_PANIC("Failed to find slab stripe");
        return nullptr;
    }
    return stripe;
}

void slab_stripe_add(stripe_id_t stripe_id, SlabStripe *stripe) {
    if (stripe == nullptr) {
        common::error("SlabStripe: stripe is null");
        DEBUG_PANIC("SlabStripe: stripe is null");
        return;
    }
    DEBUG_ASSERT(stripe_id == stripe->get_stripe_id(), "Stripe ID should be the same");
    auto res = slab_stripe_map.insert(stripe_id, stripe);
    if (!res) {
        common::error("Failed to add slab stripe with ID %lu", stripe_id);
        DEBUG_PANIC("Failed to add slab stripe");
    }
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
    while (head != nullptr) {
        auto stripe = head->get_data();
        if (safe::set_hole_on_swapping) {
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
        } else {
            int valid_count = 0;
            int slot_count_per_slab = mm::size_map.get_object_num_per_slab(size_class);
            for (int i = 0; i < ec_k; i++) {
                auto slab = stripe->get_slab(i);
                auto available_slot_num = slab->get_available_slot_num();
                valid_count += slot_count_per_slab - available_slot_num;
            }
            if (valid_count == 0) {
                // If the stripe is empty, we will remove it from the list
                auto next = head->get_next();
                ss_list.list.remove(head);
                ss_list.stripe_num--;
                for (int i = 0; i < ec_k; i++) {
                    // Set all holes to 0, meaning all slabs are empty
                    stripe->set_stripe_holes(i);
                }
                empty_stripes.push_back(stripe);
                head = next;
            } else {
                head = head->get_next();
            }
        }
    }
    (void)pthread_spin_unlock(&ss_list.lock);
}

enum MergeAbleRes {
    MergeAble,
    StripeOneEmpty,
    StripeTwoEmpty,
    AllStripesEmpty,
    NotMergeAble
};
MergeAbleRes merge_able(SlabStripe *stripe1, SlabStripe *stripe2) {
    // For ec_k slabs, if every two slabs can be merged into one slab, we will return true
    // Get free slot number of each slab in the two stripes
    // If stripe1 all free slots, we will return StripesEmpty
    // If stripe2 all free slots, we will return StripeTwoEmpty
    // If both stripes are empty, we will return AllStripesEmpty
    // If the two stripes can be merged into one slab, we will return true
    // common::info("MergeAble: stripe1 %lu, stripe2 %lu", stripe1->get_stripe_id(), stripe2->get_stripe_id());
    if (stripe1->get_stripe_id() == stripe2->get_stripe_id()) {
        // If the two stripes are the same, we will return false
        common::error("MergeAble: stripe1 and stripe2 are the same, stripe1 ID: %lu, stripe2 ID: %lu", stripe1->get_stripe_id(), stripe2->get_stripe_id());
        DEBUG_PANIC("MergeAble: stripe1 and stripe2 are the same");
        return NotMergeAble;
    }
    int free_total_1= 0;
    int free_total_2 = 0;
    auto size_class = stripe1->get_slab(0)->get_size_class();
    auto slot_num_per_slab = mm::size_map.get_object_num_per_slab(size_class);
    for (int i = 0; i < ec_k; i++) {
        auto slab1 = stripe1->get_slab(i);
        auto slab2 = stripe2->get_slab(i);
        DEBUG_ASSERT(slab1 != nullptr && slab2 != nullptr, "Slab should not be null");
        DEBUG_ASSERT(reinterpret_cast<uintptr_t>(slab1) > 0x1000 && reinterpret_cast<uintptr_t>(slab2) > 0x1000, "Slab address should be valid");
        DEBUG_ASSERT(slab1->get_size_class() == size_class, "Slab size class should match");
        DEBUG_ASSERT(slab2->get_size_class() == size_class, "Slab size class should match");

        auto available_slot_num1 = slab1->get_available_slot_num();
        auto available_slot_num2 = slab2->get_available_slot_num();
        if (available_slot_num1 + available_slot_num2 < slot_num_per_slab) {
            // If the two slabs cannot be merged into one slab, we will return false
            return NotMergeAble;
        }
        free_total_1 += available_slot_num1;
        free_total_2 += available_slot_num2;
    }
    if (free_total_1 == ec_k * slot_num_per_slab) {
        // Set stripe1 holes to 0, meaning all slabs are empty
        for (int i = 0; i < ec_k; i++) {
            stripe1->set_stripe_holes(i);
        }
        if (free_total_2 == ec_k * slot_num_per_slab) {
            // If both stripes are empty, we will return AllStripesEmpty
            for (int i = 0; i < ec_k; i++) {
                stripe2->set_stripe_holes(i);
            }
            return AllStripesEmpty;
        } else {
            // If stripe1 is empty, we will return StripeOneEmpty
            return StripeOneEmpty;
        }
    } else if (free_total_2 == ec_k * slot_num_per_slab) {
        for (int i = 0; i < ec_k; i++) {
            stripe2->set_stripe_holes(i);
        }
        return StripeTwoEmpty;
    }
    return MergeAble;
}

int SlabStripeListsLock::batch_find_merge_able_stripes(int size_class, int max_batch_num, std::vector<FIND_MERGE_ABLE_STRIPE_RESULT_INFO> &stripes) {
    int ret_code = -1;
    int found_count = 0;
    int rotate_count = 0;

    if (size_class < 0 || size_class >= num_size_classes_) {
        common::error("SlabStripeLists: size_class out of range");
        DEBUG_PANIC("SlabStripeLists: size_class out of range");
    }

    auto &ss_list = sc_lists_[size_class];
    (void)pthread_spin_lock(&ss_list.lock);

    if (ss_list.list.empty()) {
        // If the list is empty, we will return false
        (void)pthread_spin_unlock(&ss_list.lock);
        return ret_code;
    }

    if (ss_list.stripe_num < 64) {
        // If the list has less than 2 stripes, we will return false
        (void)pthread_spin_unlock(&ss_list.lock);
        return ret_code;
    }

    while (rotate_count < max_try_times && found_count < max_batch_num) {
        // Rotate the list
        auto head = ss_list.list.pop_front();
        ss_list.list.push_back(head);
        rotate_count++;

        { //debug
            auto debug_head = ss_list.list.get_head();
            // common::info("Debug: SlabStripeListsLock::batch_find_merge_able_stripes, size_class: %d, stripe_num: %d",
                    //  size_class, ss_list.stripe_num);
            // while (debug_head != nullptr) {
            //     common::info("[%p] <- [%p] -> [%p]",
            //                  debug_head->get_prev(),
            //                  debug_head,
            //                  debug_head->get_next());
            //     debug_head = debug_head->get_next();
            // }
        }

        // Get Head and Tail of the list
        // Try head and tail, if not meshable, try head->next and tail->prev
        // Until head->next == tail->prev or head == tail
        auto left_node = ss_list.list.get_head();
        auto right_node = ss_list.list.get_tail();

        while (left_node != right_node && left_node->get_prev() != right_node) {
            // common::info("Left Node: %p, Right Node: %p", left_node, right_node);
            // Check if two stripes are merge-able
            auto stripe1 = left_node->get_data();
            auto stripe2 = right_node->get_data();
            auto merge_able_ = merge_able(stripe1, stripe2);
            if (merge_able_ == AllStripesEmpty) {
                // Add two empty stripes to the result
                FIND_MERGE_ABLE_STRIPE_RESULT_INFO stripe_info (FIND_EMPTY_STRIPE, stripe1, stripe2);
                stripes.push_back(stripe_info);
                found_count++;

                // Remove the two stripes from the list
                auto next_left_node = left_node->get_next();
                auto prev_right_node = right_node->get_prev();
                ss_list.list.remove(left_node);
                ss_list.list.remove(right_node);
                ss_list.stripe_num -= 2;
                if (found_count >= max_batch_num) {
                    break;
                }
                if (next_left_node == right_node || prev_right_node == left_node) {
                    // If the next left node is the same as the right node, we will break
                    break;
                }
                left_node = next_left_node;
                right_node = prev_right_node;
            } else if (merge_able_ == StripeOneEmpty) {
                // Add stripe1 to the result
                FIND_MERGE_ABLE_STRIPE_RESULT_INFO stripe_info (FIND_EMPTY_STRIPE, stripe1, nullptr);
                stripes.push_back(stripe_info);
                found_count++;

                // Remove stripe1 from the list
                auto next_left_node = left_node->get_next();
                ss_list.list.remove(left_node);
                ss_list.stripe_num--;

                if (found_count >= max_batch_num) {
                    break;
                }

                left_node = next_left_node;
            } else if (merge_able_ == StripeTwoEmpty) {
                // Add stripe2 to the result
                FIND_MERGE_ABLE_STRIPE_RESULT_INFO stripe_info (FIND_EMPTY_STRIPE, nullptr, stripe2);
                stripes.push_back(stripe_info);
                found_count++;

                // Remove stripe2 from the list
                auto prev_right_node = right_node->get_prev();
                ss_list.list.remove(right_node);
                ss_list.stripe_num--;

                if (found_count >= max_batch_num) {
                    break;
                }

                // Move right_node to prev
                right_node = prev_right_node;
            } else if (merge_able_ == MergeAble) {
                // If two stripes are merge-able, we will add them to the result
                FIND_MERGE_ABLE_STRIPE_RESULT_INFO stripe_info (FIND_MESHABLE_STRIPE_SUCCESS, stripe1, stripe2);
                stripes.push_back(stripe_info);
                found_count++;

                // Remove the two stripes from the list
                auto next_left_node = left_node->get_next();
                auto prev_right_node = right_node->get_prev();
                ss_list.list.remove(left_node);
                ss_list.list.remove(right_node);
                ss_list.stripe_num -= 2;

                if (found_count >= max_batch_num) {
                    break;
                }

                if (next_left_node == right_node || prev_right_node == left_node) {
                    // If the next left node is the same as the right node, we will break
                    break;
                }

                left_node = next_left_node;
                right_node = prev_right_node;
            } else {
                DEBUG_ASSERT(merge_able_ == NotMergeAble, "Merge able result should be one of the defined values");
                // If two stripes are not meshable, we will try next pair
                left_node = left_node->get_next();
                right_node = right_node->get_prev();
            }
        }
    }

    if (found_count > 0) {
        ret_code = found_count;
    } else {
        // If no meshable stripes found, we will return -1
        ret_code = -1;
    }
    (void)pthread_spin_unlock(&ss_list.lock);
    return ret_code;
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

void SlabStripeListsFineLock::add_new_stripe(int size_class, SlabStripe *stripe) {
    if (size_class < 0 || size_class >= num_size_classes_) {
        common::error("SlabStripeListsFineLock: size_class out of range");
        DEBUG_PANIC("SlabStripeListsFineLock: size_class out of range");
        return;
    }
    auto &list = sc_lists_[size_class];
    (void)pthread_spin_lock(&list.delta_list.lock);
    list.delta_list.list.push_back(stripe);
    list.delta_list.stripe_num++;
    list.delta_stripe_num->store(list.delta_list.stripe_num);
    (void)pthread_spin_unlock(&list.delta_list.lock);
    debug_stripe_data_amout.fetch_add(mm::size_map.class_to_pages(size_class) * ec_m);
    add_stripe_amount.fetch_add(mm::size_map.class_to_pages(size_class) * ec_m);
}

bool SlabStripeListsFineLock::lock_current_size_class(int size_class) {
    auto &list = sc_lists_[size_class];
    auto cur_delta_stripe_num = list.delta_stripe_num->load();
    if (cur_delta_stripe_num < 64) {
        return true;
    }
    // Concat delta list to global list
    (void)pthread_spin_lock(&list.global_list.lock);
    (void)pthread_spin_lock(&list.delta_list.lock);
    list.global_list.list.concat_list(list.delta_list.list);
    cur_delta_stripe_num = list.delta_list.stripe_num;
    list.delta_list.stripe_num = 0;
    list.delta_stripe_num->store(0);
    list.global_list.stripe_num += cur_delta_stripe_num;
    (void)pthread_spin_unlock(&list.delta_list.lock);
    (void)pthread_spin_unlock(&list.global_list.lock);
    return true;
}

void SlabStripeListsFineLock::unlock_current_size_class(int size_class) {
}

void SlabStripeListsFineLock::batch_remove_empty_stripes(int size_class, std::vector<SlabStripe*> &empty_stripes) {
    if (size_class < 0 || size_class >= num_size_classes_) {
        common::error("SlabStripeListsFineLock: size_class out of range");
        DEBUG_PANIC("SlabStripeListsFineLock: size_class out of range");
        return;
    }
    int find_count = 0;
    int max_find_count = 1024 * 4;
    auto &list = sc_lists_[size_class];
    (void)pthread_spin_lock(&list.global_list.lock);
    if (list.global_list.list.empty()) {
        // If the list is empty, we will return
        (void)pthread_spin_unlock(&list.global_list.lock);
        return;
    }
    auto head = list.global_list.list.get_head();
    while (head != nullptr) {
        auto stripe = head->get_data();
        if (safe::set_hole_on_swapping) {
            if (stripe->get_holes() == 0) {
                // If the stripe is empty, we will remove it from the list
                auto next = head->get_next();
                list.global_list.list.remove(head);
                list.global_list.stripe_num--;
                find_count++;
                empty_stripes.push_back(stripe);
                head = next;
            } else {
                head = head->get_next();
            }
        } else {
            int valid_count = 0;
            DEBUG_ASSERT(size_class == stripe->get_slab(0)->get_size_class(), "Size class should match");
            int slot_count_per_slab = mm::size_map.get_object_num_per_slab(size_class);
            for (int i = 0; i < ec_k; i++) {
                auto slab = stripe->get_slab(i);
                auto available_slot_num = slab->get_available_slot_num();
                valid_count += slot_count_per_slab - available_slot_num;
            }
            if (valid_count == 0) {
                // If the stripe is empty, we will remove it from the list
                auto next = head->get_next();
                list.global_list.list.remove(head);
                list.global_list.stripe_num--;
                find_count++;
                for (int i = 0; i < ec_k; i++) {
                    // Set all holes to 0, meaning all slabs are empty
                    stripe->set_stripe_holes(i);
                }
                debug_stripe_data_amout.fetch_sub(mm::size_map.class_to_pages(size_class) * ec_m);
                // remove_stripe_amount.fetch_add(mm::size_map.class_to_pages(size_class) * ec_m);
                remove_stripe_amount.fetch_add(1);
                empty_stripes.push_back(stripe);
                head = next;
            } else {
                head = head->get_next();
            }
        }
        if (find_count >= max_find_count) {
            // We will not find too many stripes in one batch
            break;
        }
    }
    if (find_count != empty_stripes.size()) {
        common::error("SlabStripeListsFineLock: find_count %d does not match empty_stripes size %lu", find_count, empty_stripes.size());
        DEBUG_PANIC("SlabStripeListsFineLock: find_count does not match empty_stripes size");
    }
    (void)pthread_spin_unlock(&list.global_list.lock);
}

int SlabStripeListsFineLock::batch_find_merge_able_stripes(int size_class, int max_batch_num, std::vector<FIND_MERGE_ABLE_STRIPE_RESULT_INFO> &stripes) {
    int ret_code = -1;
    int found_count = 0;
    int rotate_count = 0;

    if (size_class < 0 || size_class >= num_size_classes_) {
        common::error("SlabStripeListsFineLock: size_class out of range");
        DEBUG_PANIC("SlabStripeListsFineLock: size_class out of range");
    }

    auto &list = sc_lists_[size_class];
    (void)pthread_spin_lock(&list.global_list.lock);
    if (list.global_list.list.empty()) {
        // If the list is empty, we will return false
        (void)pthread_spin_unlock(&list.global_list.lock);
        return ret_code;
    }

    if (list.global_list.stripe_num < 64) {
        // If the list has less than 2 stripes, we will return false
        (void)pthread_spin_unlock(&list.global_list.lock);
        return ret_code;
    }

    while (rotate_count < max_try_times && found_count < max_batch_num) {
        // Rotate the list
        auto head = list.global_list.list.pop_front();
        list.global_list.list.push_back(head);
        rotate_count++;

        // Get Head and Tail of the list
        // Try head and tail, if not meshable, try head->next and tail->prev
        // Until head->next == tail->prev or head == tail
        auto left_node = list.global_list.list.get_head();
        auto right_node = list.global_list.list.get_tail();

        while (left_node != right_node && left_node->get_prev() != right_node) {
            // Check if two stripes are merge-able
            auto stripe1 = left_node->get_data();
            auto stripe2 = right_node->get_data();
            auto merge_able_ = merge_able(stripe1, stripe2);
            if (merge_able_ == AllStripesEmpty) {
                // Add two empty stripes to the result
                FIND_MERGE_ABLE_STRIPE_RESULT_INFO stripe_info (FIND_EMPTY_STRIPE, stripe1, stripe2);
                stripes.push_back(stripe_info);
                found_count++;

                // Remove the two stripes from the list
                auto next_left_node = left_node->get_next();
                auto prev_right_node = right_node->get_prev();
                list.global_list.list.remove(left_node);
                list.global_list.list.remove(right_node);
                list.global_list.stripe_num -= 2;
                if (found_count >= max_batch_num) {
                    break;
                }
                if (next_left_node == right_node || prev_right_node == left_node) {
                    // If the next left node is the same as the right node, we will break
                    break;
                }
                left_node = next_left_node;
                right_node = prev_right_node;
            } else if (merge_able_ == StripeOneEmpty) {
                // Add stripe1 to the result
                FIND_MERGE_ABLE_STRIPE_RESULT_INFO stripe_info (FIND_EMPTY_STRIPE, stripe1, nullptr);
                stripes.push_back(stripe_info);
                found_count++;

                // Remove stripe1 from the list
                auto next_left_node = left_node->get_next();
                list.global_list.list.remove(left_node);
                list.global_list.stripe_num--;

                if (found_count >= max_batch_num) {
                    break;
                }
                left_node = next_left_node;
            } else if (merge_able_ == StripeTwoEmpty) {
                // Add stripe2 to the result
                FIND_MERGE_ABLE_STRIPE_RESULT_INFO stripe_info (FIND_EMPTY_STRIPE, nullptr, stripe2);
                stripes.push_back(stripe_info);
                found_count++;
                // Remove stripe2 from the list
                auto prev_right_node = right_node->get_prev();
                list.global_list.list.remove(right_node);
                list.global_list.stripe_num--;
                if (found_count >= max_batch_num) {
                    break;
                }
                // Move right_node to prev
                right_node = prev_right_node;
            } else if (merge_able_ == MergeAble) {
                // If two stripes are merge-able, we will add them to the result
                FIND_MERGE_ABLE_STRIPE_RESULT_INFO stripe_info (FIND_MESHABLE_STRIPE_SUCCESS, stripe1, stripe2);
                stripes.push_back(stripe_info);
                found_count++;
                // Remove the two stripes from the list
                auto next_left_node = left_node->get_next();
                auto prev_right_node = right_node->get_prev();
                list.global_list.list.remove(left_node);
                list.global_list.list.remove(right_node);
                list.global_list.stripe_num -= 2;
                if (found_count >= max_batch_num) {
                    break;
                }
                if (next_left_node == right_node || prev_right_node == left_node) {
                    // If the next left node is the same as the right node, we will break
                    break;
                }
                left_node = next_left_node;
                right_node = prev_right_node;
            } else {
                DEBUG_ASSERT(merge_able_ == NotMergeAble, "Merge able result should be one of the defined values");
                // If two stripes are not meshable, we will try next
                left_node = left_node->get_next();
                right_node = right_node->get_prev();
            }
        }
    }

    if (found_count > 0) {
        ret_code = found_count;
    } else {
        // If no meshable stripes found, we will return -1
        ret_code = -1;
    }
    (void)pthread_spin_unlock(&list.global_list.lock);
    return ret_code;
}

void SlabStripeListsFineLock::statistics_stripe_holes(int size_class, uint64_t *data_amount, uint64_t *hole_amount, uint64_t *frag_amount, uint64_t *uncollected_amount, uint64_t *parity_amount) {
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
    pthread_spin_lock(&ss_list.global_list.lock);
    if (ss_list.global_list.list.empty()) {
        // If the list is empty, we will return
        pthread_spin_unlock(&ss_list.global_list.lock);
        return;
    }

    auto head = ss_list.global_list.list.get_head();
    while (head != nullptr) {
        auto stripe = head->get_data();
        if (stripe == nullptr) {
            common::error("Stripe is null in statistics_stripe_holes");
            DEBUG_PANIC("Stripe is null in statistics_stripe_holes");
            pthread_spin_unlock(&ss_list.global_list.lock);
            return;
        }

        // Calculate the amount of data, holes, and fragmentation
        uint32_t actual_size_class = stripe->get_slab(0)->get_size_class();
        DEBUG_ASSERT(actual_size_class == size_class, "Size class should match");
        int using_slab = 0;
        for (int i = 0; i < ec_k; i++) {
            // If hole in here, we will count it as a hole
            // If it's hole, access slab is ilegal
            if ((stripe->get_holes() & (1 << i)) == 0) {
                // This slab is a hole, we will not count it
                continue;
            }
            auto slab = stripe->get_slab(i);
            auto slot_ = mm::size_map.get_object_num_per_slab(actual_size_class);
            auto available_slot = slab->get_available_slot_num();
            DEBUG_ASSERT(available_slot <= slot_, "Available slot should be less than total slot");
            if (available_slot < slot_) {
                *frag_amount += available_slot * mm::size_map.class_to_size(actual_size_class);
                *data_amount += (slot_ - available_slot) * mm::size_map.class_to_size(actual_size_class);
                using_slab++;
            }
        }
        if (using_slab != 0) {
            *hole_amount += (ec_k - using_slab) * mm::size_map.class_to_size(actual_size_class) * mm::size_map.get_object_num_per_slab(actual_size_class);
            *parity_amount += ec_p * mm::size_map.class_to_size(actual_size_class) * mm::size_map.get_object_num_per_slab(actual_size_class);
        } else {
            *uncollected_amount += ec_m * mm::size_map.class_to_size(actual_size_class) * mm::size_map.get_object_num_per_slab(actual_size_class);
        }
        head = head->get_next();
    }
    pthread_spin_unlock(&ss_list.global_list.lock);
    pthread_spin_lock(&ss_list.delta_list.lock);
    if (ss_list.delta_list.list.empty()) {
        // If the list is empty, we will return
        pthread_spin_unlock(&ss_list.delta_list.lock);
        return;
    }

    head = ss_list.delta_list.list.get_head();
    while (head != nullptr) {
        auto stripe = head->get_data();
        if (stripe == nullptr) {
            common::error("Stripe is null in statistics_stripe_holes");
            DEBUG_PANIC("Stripe is null in statistics_stripe_holes");
            pthread_spin_unlock(&ss_list.delta_list.lock);
            return;
        }

        // Calculate the amount of data, holes, and fragmentation
        uint32_t actual_size_class = stripe->get_slab(0)->get_size_class();
        int using_slab = 0;
        for (int i = 0; i < ec_k; i++) {
            // If hole in here, we will count it as a hole
            // If it's hole, access slab is ilegal
            if ((stripe->get_holes() & (1 << i)) == 0) {
                // This slab is a hole, we will not count it
                continue;
            }
            auto slab = stripe->get_slab(i);
            auto slot_ = mm::size_map.get_object_num_per_slab(actual_size_class);
            auto available_slot = slab->get_available_slot_num();
            if (available_slot < slot_) {
                *frag_amount += available_slot * mm::size_map.class_to_size(actual_size_class);
                *data_amount += (slot_ - available_slot) * mm::size_map.class_to_size(actual_size_class);
                using_slab++;
            }
        }
        if (using_slab != 0) {
            *hole_amount += (ec_k - using_slab) * mm::size_map.class_to_size(actual_size_class) * mm::size_map.get_object_num_per_slab(actual_size_class);
            *parity_amount += ec_p * mm::size_map.class_to_size(actual_size_class) * mm::size_map.get_object_num_per_slab(actual_size_class);
        } else {
            *uncollected_amount += ec_m * mm::size_map.class_to_size(actual_size_class) * mm::size_map.get_object_num_per_slab(actual_size_class);
        }
        head = head->get_next();
    }
    pthread_spin_unlock(&ss_list.delta_list.lock);
    common::info("Statistics for size class %d: Data Amount: %lu, Hole Amount: %lu, Fragmentation Amount: %lu, Uncollected Amount: %lu, Parity Amount: %lu",
                size_class, *data_amount, *hole_amount, *frag_amount, *uncollected_amount, *parity_amount); 
}

FIND_MESHABLE_STRIPE_RESULT SlabStripeListsFineLock::find_two_meshable_stripes(int size_class, SlabStripe** stripe1, SlabStripe** stripe2) {
    auto ret = FIND_MESHABLE_STRIPE_FAILED;
    *stripe1 = *stripe2 = nullptr;
    if (size_class < 0 || size_class >= num_size_classes_) {
        common::error("SlabStripeListsFineLock: size_class out of range");
        DEBUG_PANIC("SlabStripeListsFineLock: size_class out of range");
        return ret;
    }
    auto &list = sc_lists_[size_class];
    (void)pthread_spin_lock(&list.global_list.lock);

    if (list.global_list.list.empty()) {
        ret = FIND_MESHABLE_STRIPE_FAILED;
        (void)pthread_spin_unlock(&list.global_list.lock);
        return ret;
    }

    if (list.global_list.stripe_num < 64) {
        ret = FIND_MESHABLE_STRIPE_FAILED;
        (void)pthread_spin_unlock(&list.global_list.lock);
        return ret;
    }

    int try_count = 0;
    while (try_count < max_try_times) {
        try_count++;
        // Rotate the list
        auto head = list.global_list.list.pop_front();
        list.global_list.list.push_back(head);

        auto left_node = list.global_list.list.get_head();
        auto right_node = list.global_list.list.get_tail();
        while (left_node != right_node && left_node->get_prev() != right_node) {
            auto holes1 = left_node->get_data()->get_holes();
            auto holes2 = right_node->get_data()->get_holes();
            if (holes1 == 0 || holes2 == 0) {
                ret = FIND_EMPTY_STRIPE;
                if (holes1 == 0) {
                    *stripe1 = left_node->get_data();
                    list.global_list.list.remove(left_node);
                    list.global_list.stripe_num--;
                }
                if (holes2 == 0) {
                    *stripe2 = right_node->get_data();
                    list.global_list.list.remove(right_node);
                    list.global_list.stripe_num--;
                }
                break;
            } else if (holes1 != stripe_holes_mask && holes2 != stripe_holes_mask) {
                if (SlabStripePerfetMeshable(holes1, holes2)) {
                    *stripe1 = left_node->get_data();
                    *stripe2 = right_node->get_data();
                    ret = FIND_MESHABLE_STRIPE_SUCCESS;
                    list.global_list.list.remove(left_node);
                    list.global_list.list.remove(right_node);
                    list.global_list.stripe_num -= 2;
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

    (void)pthread_spin_unlock(&list.global_list.lock);
    return ret;
}

} // namespace ec