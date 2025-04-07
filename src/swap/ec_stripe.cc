#include "swap/ec_stripe.hh"

namespace ec {
unsigned char *encode_matrix = nullptr;
unsigned char *decode_matrix = nullptr;
unsigned char *invert_matrix = nullptr;
unsigned char *g_tbls = nullptr;

pthread_spinlock_t ec_stripe_lock;

} // namespace ec