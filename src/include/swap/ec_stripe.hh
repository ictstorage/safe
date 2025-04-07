#ifndef __EC_STRIPE_HH__
#define __EC_STRIPE_HH__

#include "common/macros.hh"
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
extern pthread_spinlock_t ec_stripe_lock;

static inline void ec_init() {
    encode_matrix = new unsigned char[KMAX * MMAX];
    decode_matrix = new unsigned char[KMAX * MMAX];
    invert_matrix = new unsigned char[KMAX * KMAX];
    g_tbls = new unsigned char[KMAX * KMAX];

    gf_gen_cauchy1_matrix(encode_matrix, ec_m, ec_k);
    ec_init_tables(ec_k, ec_p, &encode_matrix[ec_k * ec_k], g_tbls);

    pthread_spin_init(&ec_stripe_lock, PTHREAD_PROCESS_PRIVATE);
}

class ECStripe {
public:
    ECStripe(uint64_t *slab_ids);
    ~ECStripe();
    DISALLOW_COPY_AND_MOVE(ECStripe);

    uint8_t stripe_holes;
    uint64_t stripe_id;
    uint64_t slabs_id[ec_m];
};

extern std::unordered_map<uint64_t, ECStripe *> *slabid_to_stripe_map;


} // namespace ec
#endif // __EC_STRIPE_HH__