#ifndef DEBUG_ASSERT_HH
#define DEBUG_ASSERT_HH

#ifndef NDEBUG
#include <iostream>
#endif

#include <cstdlib>

namespace common {

#define ASSERT_ON 1

#ifdef ASSERT_SWITCH
#if ASSERT_SWITCH == ASSERT_ON
    #define DEBUG_ASSERT(condition, message) \
        do { \
            if (!(condition)) { \
                std::cerr << "Assertion `" #condition "` failed in " << __FILE__ \
                          << " line " << __LINE__ << ": " << message << std::endl; \
                std::abort(); \
            } \
        } while (false)

    #define DEBUG_PANIC(message) \
        do { \
            std::cerr << "Panic in " << __FILE__ << " line " << __LINE__ << ": " << message << std::endl; \
            std::abort(); \
        } while (false)

#else
    #define DEBUG_ASSERT(condition, message) ((void)0)
    #define DEBUG_PANIC(message) ((void)0)
#endif
#else
    #define DEBUG_ASSERT(condition, message) ((void)0)
    #define DEBUG_PANIC(message) ((void)0)
#endif

} // namespace common

#endif // DEBUG_ASSERT_HH