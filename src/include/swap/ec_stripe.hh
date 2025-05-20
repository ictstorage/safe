#ifndef __EC_STRIPE_HH__
#define __EC_STRIPE_HH__

#include "common/macros.hh"
#include "mm/slab.hh"
#include <cstddef>
#include <cstdint>
#include <isa-l/erasure_code.h>
#include <pthread.h>
#include <unordered_map>
namespace ec {

constexpr int ec_k = 4;
constexpr int ec_p = 1;
constexpr int ec_m = ec_k + ec_p;

#define KMAX 16
#define MMAX 16


extern unsigned char *encode_matrix, *decode_matrix;
extern unsigned char *invert_matrix, *g_tbls;

static inline void ec_init() {
    encode_matrix = new unsigned char[KMAX * MMAX];
    decode_matrix = new unsigned char[KMAX * MMAX];
    invert_matrix = new unsigned char[KMAX * KMAX];
    g_tbls = new unsigned char[KMAX * KMAX];

    gf_gen_cauchy1_matrix(encode_matrix, ec_m, ec_k);
    ec_init_tables(ec_k, ec_p, &encode_matrix[ec_k * ec_k], g_tbls);
}

using stripe_id_t = uint64_t;

// Every stripe has ec_k + ec_p slabs
// Used for cross-coding
class SlabStripe {
public:
    SlabStripe(uint64_t *slab_ids);
    ~SlabStripe();
    DISALLOW_COPY_AND_MOVE(SlabStripe);

private:
    uint8_t stripe_holes;
    stripe_id_t stripe_id;
    uint64_t slabs_id[ec_m];
};

// Every stripe has ec_k + ec_p objects
// Used for self-coding
// Stripe pointer will be stored in Slab Metadata
class ObjectStripe {
public:
    ObjectStripe(int object_num, uint32_t *objects_offset, int parity_num, uint32_t *parity_offset, mm::Slab **slabs);
    ~ObjectStripe();
    DISALLOW_COPY_AND_MOVE(ObjectStripe);

    // Get stripe id
    stripe_id_t get_stripe_id() const {
        return stripe_id;
    }

private:
    stripe_id_t stripe_id;
    uint32_t object_offset[ec_k];
    uint32_t parity_offset[ec_p];
    uint64_t slabs_id[ec_m];
};

ObjectStripe *object_stripe_lookup(stripe_id_t stripe_id);

} // namespace ec
#endif // __EC_STRIPE_HH__