cmake_minimum_required(VERSION 3.10)

project(safe)

include_directories(src/include)

# If the glibc version is compatiable with g++
# just comment this line
set(CMAKE_CXX_COMPILER "g++-9")

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

file(GLOB SAFE_LIB_SOURCES src/*.cc src/**/*.cc)
file(GLOB TEST_SOURCES test/*.cc test/**/*.cc)
file(GLOB BENCH_SOURCES bench/*.cc bench/**/*.cc)

add_library(${PROJECT_NAME} STATIC ${SAFE_LIB_SOURCES})

foreach(TEST_SOURCE ${TEST_SOURCES})
    get_filename_component(TEST_NAME ${TEST_SOURCE} NAME_WE)
    get_filename_component(TEST_DIR ${TEST_SOURCE} DIRECTORY)
    string(REPLACE "${CMAKE_SOURCE_DIR}/test" "${CMAKE_BINARY_DIR}/test" TEST_OUTPUT_DIR ${TEST_DIR})
    add_executable(${TEST_NAME} ${TEST_SOURCE})
    set_target_properties(${TEST_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${TEST_OUTPUT_DIR})
    target_link_libraries(${TEST_NAME} ${PROJECT_NAME} pthread ibverbs isal tbb)
endforeach()

foreach(BENCH_SOURCE ${BENCH_SOURCES})
    get_filename_component(BENCH_NAME ${BENCH_SOURCE} NAME_WE)
    get_filename_component(BENCH_DIR ${BENCH_SOURCE} DIRECTORY)
    string(REPLACE "${CMAKE_SOURCE_DIR}/bench" "${CMAKE_BINARY_DIR}/bench" BENCH_OUTPUT_DIR ${BENCH_DIR})
    add_executable(${BENCH_NAME} ${BENCH_SOURCE})
    set_target_properties(${BENCH_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${BENCH_OUTPUT_DIR})
    target_link_libraries(${BENCH_NAME} ${PROJECT_NAME} pthread ibverbs isal tbb)
endforeach()

# Add mn_runtime executable file
add_executable(safe_mn_runtime src/mn/mn_runtime.cc)
set_target_properties(safe_mn_runtime PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/mn)
target_link_libraries(safe_mn_runtime ${PROJECT_NAME} pthread ibverbs isal tbb)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# DEBUG_LOG will be passed to program as a macro.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_definitions(-DDEBUG_LOG=1)
    message(STATUS "------!!!--------")
    message(STATUS "Debug log is ON")
    message(STATUS "------!!!--------")
else()
    add_definitions(-DDEBUG_LOG=2)
endif()

# ASSERT_SWITCH will be passed to program as a macro.
if (true)
    add_definitions(-DASSERT_SWITCH=1)
    message(STATUS "------!!!--------")
    message(STATUS "ASSERT is ON")
    message(STATUS "------!!!--------")
endif()
