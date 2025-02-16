#ifndef DEBUG_INFO_H
#define DEBUG_INFO_H

#include <cstdarg>
#include <iostream>

namespace common{

enum class OutputType {
    Console,
    File
};

// Check CMakeLists.txt for the definition of DEBUG_LOG
#define DEBUG_LOG_ON 1

// extern OutputType debug_output_type;

static inline void error(const char* format, ...) {
    va_list args;
    va_start(args, format);

    char buffer[1024];
    vsnprintf(buffer, sizeof(buffer), format, args);

    va_end(args);

    std::cout << "[Error]: " << buffer << std::endl;
}

static inline void info(const char* format, ...) {
    va_list args;
    va_start(args, format);

    char buffer[1024];
    vsnprintf(buffer, sizeof(buffer), format, args);

    va_end(args);

    std::cout << "[Info]: " << buffer << std::endl;
}

static inline void debug(const char* format, ...) {
#ifdef DEBUG_LOG
#if DEBUG_LOG == DEBUG_LOG_ON
    va_list args;
    va_start(args, format);

    char buffer[1024];
    vsnprintf(buffer, sizeof(buffer), format, args);

    va_end(args);

    // if (debug_output_type == OutputType::Console) {
    std::cout << buffer << std::endl;
    // } else {
    // std::ofstream outfile("/tmp/genesis_debug_info.log", std::ios_base::app);
    // if (outfile.is_open()) {
    //     outfile << buffer << std::endl;
    //     outfile.close();
    // }
    // }
#endif
#endif
}

static inline void trace(const char* format, ...) {
#ifdef DEBUG_TRACE
#if DEBUG_TRACE == DEBUG_TRACE_ON
    va_list args;
    va_start(args, format);

    char buffer[1024];
    vsnprintf(buffer, sizeof(buffer), format, args);

    va_end(args);

    // if (debug_output_type == OutputType::Console) {
    std::cout << buffer << std::endl;
    // } else {
    // std::ofstream outfile("/tmp/genesis_debug_info.log", std::ios_base::app);
    // if (outfile.is_open()) {
    //     outfile << buffer << std::endl;
    //     outfile.close();
    // }
    // }
#endif
#endif
}

} // namespace common

#endif // DEBUG_INFO_H