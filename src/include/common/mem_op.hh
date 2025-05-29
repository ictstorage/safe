#ifndef COMMON_MEM_OP_HH
#define COMMON_MEM_OP_HH

#include <cstddef>

namespace common {
// n is the number of 8-bytes to copy
// Address needs to be aligned to 8-bytes !!
static inline void memcpy_movsq(void *dest, const void *src, size_t n_quadwords) {
    if (n_quadwords == 0) return;
    asm volatile (
        "rep movsq"
        : "+D" (dest), "+S" (src), "+c" (n_quadwords) // Output operands: dest in RDI, src in RSI, n_quadwords in RCX
        :                                             // Input operands: none
        : "memory"                                    // Clobbers: memory
    );
}

} // namespace common

#endif // COMMON_MEM_OP_HH