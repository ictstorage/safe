#include "swap/ec_stripe.hh"
#include "common/concurrent_map.hh"
#include "common/debug_assert.hh"
#include <cstdint>
#include <sys/types.h>

namespace ec {
unsigned char *encode_matrix = nullptr;
unsigned char *decode_matrix = nullptr;
unsigned char *invert_matrix = nullptr;
unsigned int decode_index[16] = {0};
unsigned char *g_tbls = nullptr;
unsigned char *g_de_tbls = nullptr;

std::atomic<uint64_t> stripe_id_counter{0};
common::ConcurrentMap<stripe_id_t, ObjectStripe *> stripe_map;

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