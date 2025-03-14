// Write a test for Local Memory Management
// Test Content:
// 1.
// Set object connent to the address of RemotablePointer
// Dereference the object
// Check if the object is the same as the original object
//
// 2.
// Report the slab in the global slab list every 5 seconds
//


#include "api/api.hh"
#include "common/debug_info.hh"
#include "mm/thread_slab_cache.hh"
#include "safe_config.hh"
#include "mm/mm.hh"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <random>
#include <sys/types.h>
#include <vector>
#include <thread>

uint64_t cap;
std::atomic<uint64_t> memory_usage(0);
std::mt19937_64 *gen;
std::uniform_int_distribution<uint64_t> *dist;

// 50% object 0-64B
// 30% object 64B-1KB
// 10% object 1KB-8KB
// 5% object 8KB-64KB
// 5% object 64KB-256KB
size_t random_object_size_generation() {
    int r =  (*dist)(*gen)% 100;
    if (r < 50) {
        return (*dist)(*gen) % 64;
    } else if (r < 80) {
        return 64 + (*dist)(*gen) % 960;
    } else if (r < 90) {
        return 1024 + (*dist)(*gen) % 7168;
    } else if (r < 95) {
        return 8192 + (*dist)(*gen) % 57344;
    } else {
        return 65536 + (*dist)(*gen) % 196608;
    }
    // else {
    //     return 262144 + (*dist)(*gen) % 786432;
    // }
}
uint64_t random_idx_generation(uint64_t limit) {
    // Generate 90% idx less than limit / 10
    // 10% idx more than limit / 10
    if (limit < 20) {
        return limit - 1;
    }
    uint64_t branch = (*dist)(*gen) % 99;
    if (branch < 90) {
        return (*dist)(*gen) % (limit / 10 - 1);
    }
    return (*dist)(*gen) % (limit - 1);
}

void test_func(int tid) {
    common::info("Thread %lu start", tid);

    safe::safe_mutator_register();

    // Allocate or reference objects randomly
    // Until the memory usage reaches the 80% of the capacity
    std::vector<safe::RemotablePointer*> objects;
    uint64_t dereference_count = 0;
    while (true) {
        // Randomly allocate or reference objects
        if ((*dist)(*gen) % 10 == 0 && memory_usage.load() < (cap * 8) / 10) {
            // Allocate an object
            auto size = random_object_size_generation();
            auto obj = safe::salloc(size);
            if (obj == nullptr) {
                common::error("Object allocation failed");
                return;
            }
            // Set object content to the RemotablePointer address
            auto ptr = obj->dereference();
            uint64_t content = reinterpret_cast<uint64_t>(obj);
            memcpy(ptr, &content, sizeof(uint64_t));
            objects.push_back(obj);
            obj->cancel_dereference();
            memory_usage.fetch_add(size);
            static int c = 1;
            if (tid == 0 && memory_usage.load() > c * 1 * GiB) {
                common::info("Memory usage: %lu", memory_usage.load());
                c++;
            }
        } else {
            if (objects.size() == 0) {
                continue;
            }
            // Reference an object
            // auto idx = (*dist)(*gen) % objects.size();
            auto limit = objects.size();
            auto idx = random_idx_generation(limit);
            auto obj = objects[idx];
            if (obj == nullptr) {
                common::error("Object is nullptr");
                return;
            }
            auto ptr = obj->dereference();
            // Check if object value is the RemotablePointer address
            auto content = *reinterpret_cast<uint64_t*>(ptr);
            if (content != reinterpret_cast<uint64_t>(obj)) {
                common::error("Object value is not the RemotablePointer address");
                return;
            }
            obj->cancel_dereference();
            dereference_count++;
            if (dereference_count % 2000000 == 0) {
                common::info("Thread %lu dereference %lu objects", tid, dereference_count);
            }
        }
    }
    common::info("Thread %lu finish", tid);
}

int main(int argc, char **argv) {
    // Set random seed
    std::random_device rd;
    gen = new std::mt19937_64(rd());

    safe::safe_init(argc, argv);
    cap = safe::safe_get_capacity();

    dist = new std::uniform_int_distribution<uint64_t>(0, cap);
    auto threads_num = safe::test_config.thread_num;

    // Start 32 threads to test
    std::vector<std::thread> threads;
    for (int i = 0; i < threads_num; i++) {
        threads.push_back(std::thread(test_func, i));
    }

    // Wait for all threads to finish
    for (int i = 0; i < threads_num; i++) {
        threads[i].join();
    }

    safe::safe_exit();
    common::info("Test finish");

    return 0;

}