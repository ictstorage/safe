#ifndef DEBUG_ASSERT_HH
#define DEBUG_ASSERT_HH

#ifndef NDEBUG
#include <iostream>
#endif

#include <cstdlib>

namespace common {

#ifdef NDEBUG
    #define DEBUG_ASSERT(condition, message) ((void)0)
#else
    #define DEBUG_ASSERT(condition, message) \
        do { \
            if (!(condition)) { \
                std::cerr << "Assertion `" #condition "` failed in " << __FILE__ \
                          << " line " << __LINE__ << ": " << message << std::endl; \
                std::abort(); \
            } \
        } while (false)
#endif

} // namespace common

#endif // DEBUG_ASSERT_HH