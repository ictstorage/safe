#ifndef MM_CONFIG_HH
#define MM_CONFIG_HH

#include <cstdint>

namespace mm {

#define KiB (1024ULL)
#define MiB (1024ULL * KiB)
#define GiB (1024ULL * MiB)

const uint32_t page_shift_ = 13;
const uint32_t page_size_ = 1 << page_shift_;

} // namespace mm

#endif // MM_CONFIG_HH