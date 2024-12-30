#ifndef MM_HH
#define MM_HH


#include <cstdint>

namespace mm {

#define KiB (1024ULL)
#define MiB (1024ULL * KiB)
#define GiB (1024ULL * MiB)

const uint64_t page_size_ = 16 * KiB;


} // namespace mm

#endif // MM_HH