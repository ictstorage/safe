#ifndef __EC_STRIPE_HH__
#define __EC_STRIPE_HH__

#include "common/macros.hh"
#include "mm/slab.hh"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <isa-l/erasure_code.h>
#include <isa-l/igzip_lib.h>
#include <pthread.h>
#include <unordered_map>
namespace ec {

constexpr int ec_k = 4;
constexpr int ec_p = 1;
constexpr int ec_m = ec_k + ec_p;

#define TEST_SOURCES 16
#define KMAX TEST_SOURCES
#define MMAX TEST_SOURCES

// Generate errors
static void gen_err_list(unsigned char *src_err_list, unsigned char *src_in_err,
                         int *pnerrs, int *pnsrcerrs, int k, int m, int fail_node) {
  int i, err;
  int nerrs = 0, nsrcerrs = 0;
  // Onlt generate one error in source data
  for (i = 0, nerrs = 0, nsrcerrs = 0; i < m && nerrs < m - k; i++) {
    if (i == fail_node) {
      src_in_err[i] = 1;
      src_err_list[nerrs++] = i;
      if (i < k) {
        nsrcerrs++;
      }
      continue;
    }
  }
  *pnerrs = nerrs;
  *pnsrcerrs = nsrcerrs;
}

typedef unsigned char u8;
#define NO_INVERT_MATRIX -2 // Error code: Matrix is not invertible
// Generate decode matrix from encode matrix
static int
gf_gen_decode_matrix(unsigned char *encode_matrix, unsigned char *decode_matrix,
                     unsigned char *invert_matrix, unsigned int *decode_index,
                     unsigned char *src_err_list, unsigned char *src_in_err, int nerrs,
                     int nsrcerrs, int k, int m)
{
        int i, j, p;
        int r;
        unsigned char *backup, *b, s;
        int incr = 0;

        b = (u8 *)malloc(MMAX * KMAX);
        backup = (u8 *)malloc(MMAX * KMAX);

        if (b == NULL || backup == NULL) {
                printf("Test failure! Error with malloc\n");
                free(b);
                free(backup);
                return -1;
        }
        // Construct matrix b by removing error rows
        for (i = 0, r = 0; i < k; i++, r++) {
                while (src_in_err[r])
                        r++;
                for (j = 0; j < k; j++) {
                        b[k * i + j] = encode_matrix[k * r + j];
                        backup[k * i + j] = encode_matrix[k * r + j];
                }
                decode_index[i] = r;
        }
        incr = 0;
        while (gf_invert_matrix(b, invert_matrix, k) < 0) {
                if (nerrs == (m - k)) {
                        free(b);
                        free(backup);
                        printf("BAD MATRIX\n");
                        return NO_INVERT_MATRIX;
                }
                incr++;
                memcpy(b, backup, MMAX * KMAX);
                for (i = nsrcerrs; i < nerrs - nsrcerrs; i++) {
                        if (src_err_list[i] == (decode_index[k - 1] + incr)) {
                                // skip the erased parity line
                                incr++;
                                continue;
                        }
                }
                if (decode_index[k - 1] + incr >= m) {
                        free(b);
                        free(backup);
                        printf("BAD MATRIX\n");
                        return NO_INVERT_MATRIX;
                }
                decode_index[k - 1] += incr;
                for (j = 0; j < k; j++)
                        b[k * (k - 1) + j] = encode_matrix[k * decode_index[k - 1] + j];
        };

        for (i = 0; i < nsrcerrs; i++) {
                for (j = 0; j < k; j++) {
                        decode_matrix[k * i + j] = invert_matrix[k * src_err_list[i] + j];
                }
        }
        /* src_err_list from encode_matrix * invert of b for parity decoding */
        for (p = nsrcerrs; p < nerrs; p++) {
                for (i = 0; i < k; i++) {
                        s = 0;
                        for (j = 0; j < k; j++)
                                s ^= gf_mul(invert_matrix[j * k + i],
                                            encode_matrix[k * src_err_list[p] + j]);

                        decode_matrix[k * p + i] = s;
                }
        }
        free(b);
        free(backup);
        return 0;
}

extern unsigned char *encode_matrix, *decode_matrix;
extern unsigned int decode_index[KMAX];
extern unsigned char *invert_matrix, *g_tbls, *g_de_tbls;

static inline void ec_init(int failure_node = -1) {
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
}

using stripe_id_t = uint64_t;

// Every stripe has ec_k + ec_p slabs
// Used for cross-coding
class SlabStripe {
public:
    SlabStripe(int slab_num, mm::Slab **slabs);
    ~SlabStripe();
    DISALLOW_COPY_AND_MOVE(SlabStripe);

    // Get stripe id
    stripe_id_t get_stripe_id() const {
        return stripe_id;
    }

    mm::Slab *get_slab(int index) const {
        if (index < 0 || index >= ec_m) {
            common::error("SlabStripe: index out of range");
            DEBUG_PANIC("SlabStripe: index out of range");
            return nullptr;
        }
        return slabs_[index];
    }

private:
    uint8_t stripe_holes;
    stripe_id_t stripe_id;
    mm::Slab *slabs_[ec_m];
};

// Every stripe has ec_k + ec_p objects
// Used for self-coding
// Stripe pointer will be stored in Slab Metadata
class ObjectStripe {
public:
    ObjectStripe(int object_num, uint32_t *objects_offset, int parity_num, uint32_t *parity_offset, mm::Slab **slabs);
    ~ObjectStripe() {}
    DISALLOW_COPY_AND_MOVE(ObjectStripe);

    // Get stripe id
    stripe_id_t get_stripe_id() const {
        return stripe_id_;
    }

    mm::Slab *get_slab(int index) const {
        if (index < 0 || index >= ec_m) {
            common::error("ObjectStripe: index out of range");
            DEBUG_PANIC("ObjectStripe: index out of range");
            return nullptr;
        }
        return slabs_[index];
    }

    // Get object offset
    uint32_t get_object_offset(int index) const {
        if (index < 0 || index >= ec_k) {
            common::error("ObjectStripe: index out of range");
            DEBUG_PANIC("ObjectStripe: index out of range");
            return 0;
        }
        return objects_offset_[index];
    }

    // Get parity offset
    uint32_t get_parity_offset(int index) const {
        if (index < 0 || index >= ec_p) {
            common::error("ObjectStripe: index out of range");
            DEBUG_PANIC("ObjectStripe: index out of range");
            return 0;
        }
        return parity_offset_[index];
    }

    void debug_set_rp(uint64_t rp_addr) {
        this->rp_addr = rp_addr;
    }

    uint64_t debug_get_rp() {
        return rp_addr;
    }

    void debug_set_rma_write_remote_object_addr(uint64_t addr, int index) {
        if (index < 0 || index >= ec_k) {
            common::error("ObjectStripe: index out of range");
            DEBUG_PANIC("ObjectStripe: index out of range");
            return;
        }
        rma_write_remote_object_addr[index] = addr;
    }

    uint64_t debug_get_rma_write_remote_object_addr(int index) {
        if (index < 0 || index >= ec_k) {
            common::error("ObjectStripe: index out of range");
            DEBUG_PANIC("ObjectStripe: index out of range");
            return 0;
        }
        return rma_write_remote_object_addr[index];
    }

private:
    stripe_id_t stripe_id_;
    uint32_t objects_offset_[ec_k];
    uint32_t parity_offset_[ec_p];
    mm::Slab *slabs_[ec_m];

    // Used for debugging
    uint64_t rp_addr;
    uint64_t rma_write_remote_object_addr[ec_k];
};

ObjectStripe *object_stripe_find_and_remove(stripe_id_t stripe_id);

} // namespace ec
#endif // __EC_STRIPE_HH__