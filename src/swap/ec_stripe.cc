#include "swap/ec_stripe.hh"
#include "common/concurrent_map.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/normal_list.hh"
#include "mm/sizemap.hh"
#include <cstdint>
#include <cstdio>
#include <sys/types.h>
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
std::vector<common::LinkedList<SlabStripe *>> slab_stripe_lists;
std::vector<pthread_spinlock_t *> slab_stripe_list_locks;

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
    for (int i = 0; i < mm::size_map.get_size_class_num(); i++) {
        slab_stripe_lists.push_back(common::LinkedList<SlabStripe *>());
        auto lock = new pthread_spinlock_t;
        pthread_spin_init(lock, PTHREAD_PROCESS_PRIVATE);
        slab_stripe_list_locks.push_back(lock);
    }
}

stripe_id_t new_stripe_id() {
    return stripe_id_counter.fetch_add(1);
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
    pthread_spin_lock(slab_stripe_list_locks[size_class]);
    slab_stripe_lists[size_class].push_back(this);
    pthread_spin_unlock(slab_stripe_list_locks[size_class]);
}

void statistics_stripe_holes(int size_class, uint64_t *data_amount, uint64_t *hole_amount, uint64_t *frag_amount) {
    // This function is used to collect statistics about stripe holes
    // It can be used for debugging and performance analysis
    pthread_spin_lock(slab_stripe_list_locks[size_class]);
    *hole_amount = 0;
    *data_amount = 0;
    *frag_amount = 0;
    auto head = slab_stripe_lists[size_class].get_head();
    while (head != nullptr) {
        auto stripe = head->get_data();
        auto using_slab = 0;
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
        *hole_amount += (ec_k - using_slab) * mm::size_map.class_to_size(size_class) * mm::size_map.get_object_num_per_slab(size_class);
        head = head->get_next();
    }
    pthread_spin_unlock(slab_stripe_list_locks[size_class]);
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


} // namespace ec