#ifndef __EC_STRIPE_HH__
#define __EC_STRIPE_HH__

#include "common/macros.hh"
#include "common/normal_list.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <isa-l/erasure_code.h>
#include <isa-l/gf_vect_mul.h>
#include <isa-l/igzip_lib.h>
#include <memory>
#include <pthread.h>
#include <vector>
namespace ec {

constexpr int ec_k = 4;
constexpr int ec_p = 2;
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

void ec_init(int failure_node = -1);

using stripe_id_t = uint64_t;

constexpr uint8_t stripe_holes_mask = (1 << ec_k) - 1;

uint64_t get_add_stripe_amount();
uint64_t get_remove_stripe_amount();

// Every stripe has ec_k + ec_p slabs
// Used for cross-coding
class SlabStripe {
public:
    SlabStripe(int slab_num, mm::Slab **slabs);
    ~SlabStripe() {
        // Set all 0
        stripe_holes.store(0); // Initially, all holes are available
        stripe_id = 0;
        memset(slabs_, 0, sizeof(mm::Slab*) * ec_m);
    }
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

    uint8_t get_holes() const {
        return stripe_holes.load();
    }

    void set_stripe_holes(int index) {
        if (index < 0 || index >= ec_k) {
            common::error("SlabStripe: index out of range: %d", index);
            DEBUG_PANIC("SlabStripe: index out of range");
            return;
        }
        uint8_t current_holes = stripe_holes.load();
        // CAS until success
        // Set the hole bit 0
        uint8_t new_holes = current_holes & (~(1 << index));
        while (!stripe_holes.compare_exchange_strong(current_holes, new_holes)) {
            // Keep trying until successful
            current_holes = stripe_holes.load();
        }
    }


private:
    // 1 for data, 0 for hole
    std::atomic<uint8_t> stripe_holes;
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
SlabStripe *slab_stripe_find(stripe_id_t stripe_id);
void slab_stripe_add(stripe_id_t stripe_id, SlabStripe *stripe);

struct SlabStripeList {
    common::LinkedList<SlabStripe*> list;
    int stripe_num = 0; // Number of stripes in the list
    pthread_spinlock_t lock;

    SlabStripeList() {
        if (pthread_spin_init(&lock, PTHREAD_PROCESS_PRIVATE) != 0) {
            common::error("Failed to initialize spinlock for SlabStripeList");
            DEBUG_PANIC("Failed to initialize spinlock in SlabStripeList");
        }
        list = common::LinkedList<SlabStripe*>();
    }
    ~SlabStripeList() {
        pthread_spin_destroy(&lock);
    }
};

enum FIND_MESHABLE_STRIPE_RESULT {
    FIND_MESHABLE_STRIPE_SUCCESS = 101,
    FIND_EMPTY_STRIPE = 201,
    FIND_MESHABLE_STRIPE_FAILED = 301
};

struct FIND_MERGE_ABLE_STRIPE_RESULT_INFO {
    FIND_MESHABLE_STRIPE_RESULT result;
    SlabStripe *stripe1;
    SlabStripe *stripe2;

    FIND_MERGE_ABLE_STRIPE_RESULT_INFO(FIND_MESHABLE_STRIPE_RESULT res, SlabStripe *s1 = nullptr, SlabStripe *s2 = nullptr)
        : result(res), stripe1(s1), stripe2(s2) {}
};

// Virtual class for SlabStripeLists
class SlabStripeListsGeneric {
public:
    SlabStripeListsGeneric() = default;
    virtual ~SlabStripeListsGeneric() {}
    DISALLOW_COPY_AND_MOVE(SlabStripeListsGeneric);

    virtual void add_new_stripe(int size_class, SlabStripe *stripe) = 0;
    virtual FIND_MESHABLE_STRIPE_RESULT find_two_meshable_stripes(int size_class, SlabStripe **stripe1, SlabStripe **stripe2) = 0;
    virtual int batch_find_merge_able_stripes(int size_class, int max_batch_num, std::vector<FIND_MERGE_ABLE_STRIPE_RESULT_INFO> &stripes) = 0;
    virtual void batch_remove_empty_stripes(int size_class, std::vector<SlabStripe*> &empty_stripes) = 0;
    virtual bool lock_current_size_class(int size_class) = 0;
    virtual void unlock_current_size_class(int size_class) = 0;
    virtual void statistics_stripe_holes(int size_class, uint64_t *data_amount, uint64_t *hole_amount,
        uint64_t *frag_amount, uint64_t *uncollected_amount, uint64_t *parity_amount) = 0;
};

extern std::atomic<uint64_t>debug_stripe_data_amout;
extern std::unique_ptr<SlabStripeListsGeneric> slab_stripe_lists_cc_; // Cross-coding stripe lists
extern std::unique_ptr<SlabStripeListsGeneric> slab_stripe_lists_sc_; // Self-coding stripe lists

// Trivial lock implementation for SlabStripeLists
class SlabStripeListsLock : virtual public SlabStripeListsGeneric {
public:
    SlabStripeListsLock(int num_size_classes) {
        if (num_size_classes <= 0) {
            common::error("SlabStripeListsLock: num_size_classes should be greater than 0");
            DEBUG_PANIC("SlabStripeListsLock: num_size_classes should be greater than 0");
            return;
        }

        if (num_size_classes > mm::size_map.get_size_class_num()) {
            common::error("SlabStripeListsLock: num_size_classes should be less than or equal to size class number");
            DEBUG_PANIC("SlabStripeListsLock: num_size_classes should be less than or equal to size class number");
            return;
        }

        num_size_classes_ = num_size_classes;
        for (int i = 0; i < num_size_classes; i++) {
            sc_lists_.push_back(SlabStripeList());
        }
    }
    ~SlabStripeListsLock() {}
    DISALLOW_COPY_AND_MOVE(SlabStripeListsLock);

    void add_new_stripe(int size_class, SlabStripe *stripe) {
        if (size_class < 0 || size_class >= num_size_classes_) {
            common::error("SlabStripeListsLock: size_class out of range");
            DEBUG_PANIC("SlabStripeListsLock: size_class out of range");
            return;
        }
        auto &list = sc_lists_[size_class];
        (void)pthread_spin_lock(&list.lock);
        list.list.insert_head(stripe);
        list.stripe_num++;
        (void)pthread_spin_unlock(&list.lock);
    }

    void batch_remove_empty_stripes(int size_class, std::vector<SlabStripe*> &empty_stripes);

    FIND_MESHABLE_STRIPE_RESULT find_two_meshable_stripes(int size_class, SlabStripe **stripe1, SlabStripe **stripe2);
    int batch_find_merge_able_stripes(int size_class, int max_batch_num, std::vector<FIND_MERGE_ABLE_STRIPE_RESULT_INFO> &stripes);

    // Implement lock and unlock methods
    // Just do nothing for this trivial implementation
    bool lock_current_size_class(int size_class) {
        return true; // No-op for this trivial implementation
    }
    void unlock_current_size_class(int size_class) {
        // No-op for this trivial implementation
    }

    void statistics_stripe_holes(int size_class, uint64_t *data_amount, uint64_t *hole_amount, uint64_t *frag_amount, uint64_t *uncollected_amount, uint64_t *parity_amount);
private:
    std::vector<SlabStripeList> sc_lists_;
    int num_size_classes_;
    int max_try_times= 64; // From MESH paper
};

class SlabStripeListsFineLock : virtual public SlabStripeListsGeneric {
public:
    SlabStripeListsFineLock(int num_size_classes) {
        num_size_classes_ = num_size_classes;
        for (int i = 0; i < num_size_classes; i++) {
            sc_lists_.push_back(PerSizeClassStripList());
            gc_ing.push_back(new std::atomic<int>(0));
            gc_ing[i]->store(0);
        }
    }
    ~SlabStripeListsFineLock(){}
    DISALLOW_COPY_AND_MOVE(SlabStripeListsFineLock);

    // Prepares a size class for scanning.
    // Acquires a lock to mark the size class as being scanned for this session.
    // Swaps the roles of UsingList and ScanList.
    // Ensures that additions to the list that becomes the ScanList are complete.
    bool lock_current_size_class(int size_class);

    // Adds a new stripe to the UsingList for the specified size_class.
    void add_new_stripe(int size_class, SlabStripe* stripe);

    // Finds two "meshable" stripes in the ScanList for the specified size_class.
    // This method should be called by the thread that holds the scan lock
    // (i.e., after calling lock_current_size_class).
    // If two meshable stripes are found, they are pointed to by stripe1 and stripe2,
    // removed from the ScanList, and the function returns true. Otherwise, returns false.
    // The definition of "meshable" depends on specific application logic.
    FIND_MESHABLE_STRIPE_RESULT find_two_meshable_stripes(int size_class, SlabStripe** stripe1, SlabStripe** stripe2);
    int batch_find_merge_able_stripes(int size_class, int max_batch_num, std::vector<FIND_MERGE_ABLE_STRIPE_RESULT_INFO> &stripes);
    void batch_remove_empty_stripes(int size_class, std::vector<SlabStripe*> &empty_stripes);

    // Releases the lock marking the size class as being scanned,
    // indicating the scan session is complete for this size_class.
    void unlock_current_size_class(int size_class);
    void statistics_stripe_holes(int size_class, uint64_t *data_amount, uint64_t *hole_amount, uint64_t *frag_amount, uint64_t *uncollected_amount, uint64_t *parity_amount);
private:
        // Lock order:
        // global list lock -> delta list lock
        struct PerSizeClassStripList {
            PerSizeClassStripList() {
                delta_stripe_num = new std::atomic<int>(0);
            }
            // ~PerSizeClassStripList() {}

            SlabStripeList delta_list;
            SlabStripeList global_list;
            std::atomic<int>* delta_stripe_num; // Number of stripes in the delta list
        };

    std::vector<PerSizeClassStripList> sc_lists_;
    int num_size_classes_;
    int max_try_times = 64; // From MESH paper
    std::vector<std::atomic<int>*> gc_ing;
};

} // namespace ec
#endif // __EC_STRIPE_HH__