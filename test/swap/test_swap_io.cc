// Write a test for Whole Remote Memory System
// Test Content:
// 1.
// Set object connent to the address of RemotablePointer
// Dereference the object
// Check if the object is the same as the original object
//
// 2.
// Report the slab in the global slab list every 5 seconds
//
// 3.
// Report Swap I/O


#include "api/api.hh"
#include "common/debug_info.hh"
#include "mm/page.hh"
#include "mm/sizemap.hh"
#include "mm/thread_slab_cache.hh"
#include "safe_config.hh"
#include "mm/mm.hh"
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <random>
#include <sys/types.h>
#include <unistd.h>
#include <vector>
#include <thread>

uint64_t cap;
std::atomic<uint64_t> memory_usage(0);
std::mt19937_64 *gen;
std::uniform_int_distribution<uint64_t> *dist;

pthread_barrier_t barrier;

// Hot Access percentage
constexpr int hot_access_percentage = 80;
constexpr int warm_access_percentage = 17;
constexpr int hot_opccupancy_percentage = 10;
constexpr int warm_opccupancy_percentage = 20;
std::atomic<uint64_t> dereference_count{0};
std::chrono::time_point<std::chrono::system_clock> start_time;

// 55% object 0-64B
// 30% object 64B-1KB
// 14% object 1KB-8KB
// 0.9% object 8KB-64KB
// 0.1% object 64KB-256KB
size_t random_object_size_generation() {
    int r =  (*dist)(*gen)% 1000;
    if (r < 550) {
        return (*dist)(*gen) % 64;
    } else if (r < 800) {
        return 64 + (*dist)(*gen) % 960;
    } else if (r < 990) {
        return 1024 + (*dist)(*gen) % 7168;
    } else if (r < 999) {
        return 8192 + (*dist)(*gen) % 57344;
    } else {
        return 65536 + (*dist)(*gen) % 196608;
    }
    // else {
    //     return 262144 + (*dist)(*gen) % 786432;
    // }
}
uint64_t random_idx_generation(uint64_t limit) {
    if (limit < 20) {
        return limit - 1;
    }
    uint64_t branch = (*dist)(*gen) % 99;
    auto max_hot_idx = limit * hot_opccupancy_percentage / 100 - 1;
    auto hot_num = limit * hot_access_percentage / 100;
    auto max_warm_idx = max_hot_idx + limit * warm_opccupancy_percentage / 100 - 1;
    auto warm_num = limit * warm_access_percentage / 100;
    uint64_t res = 0;
    if (branch < hot_access_percentage) {
        res = (*dist)(*gen) % hot_num;
    } else if (branch < hot_access_percentage + warm_access_percentage) {
        res = max_hot_idx + (*dist)(*gen) % warm_num;
    } else {
        res = max_warm_idx + (*dist)(*gen) % (limit - max_warm_idx);
    }
    return res;
}

void test_func(int tid) {
    common::info("Thread %lu start", tid);
    pthread_barrier_wait(&barrier);
    safe::safe_mutator_register();
    pthread_barrier_wait(&barrier);
    static int count = 0;

    auto start = std::chrono::system_clock::now();

    // Allocate or reference objects randomly
    // Until the memory usage reaches the 80% of the capacity
    std::vector<safe::RemotablePointer*> objects;
    while (true) {
        // Randomly allocate or reference objects
        // if ((*dist)(*gen) % 10 != 0 && memory_usage.load() < (cap * 7) / 10) {
        if (memory_usage.load() < (cap * 8) / 10) {
            // Allocate an object
            // auto size = random_object_size_generation();
            auto size = mm::size_map.class_to_size(47);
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
            if (count == 0) {
                pthread_barrier_wait(&barrier);
                if (tid == 0) {
                    start_time = std::chrono::system_clock::now();
                }
                count++;
            }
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
                common::error("Object value is not the RemotablePointer address, value: %p, address: %p, size class: %d", content, reinterpret_cast<uint64_t>(obj), obj->get_size_class());
                return;
            }
            obj->cancel_dereference();
            dereference_count.fetch_add(1);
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

    pthread_barrier_init(&barrier, nullptr, safe::test_config.thread_num);

    common::info("Capacity: %lu", cap);

    dist = new std::uniform_int_distribution<uint64_t>(0, cap);
    auto threads_num = safe::test_config.thread_num;

    // Start 32 threads to test
    std::vector<std::thread> threads;
    for (int i = 0; i < threads_num; i++) {
        threads.push_back(std::thread(test_func, i));
    }

    // Start a thread to report memory usage
    std::thread reporter([]() {
        while (true) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            safe::report_memory_statistics();
            if (dereference_count.load() == 0) {
                continue;
            }
            common::info("Dereference %lu objects", dereference_count.load());
            auto cur = std::chrono::system_clock::now();
            auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(cur - start_time);
            // Calculate the dereference bandwidth
            auto bandwidth = (((double)dereference_count.load() * 8 * KiB / duration.count()) * 1000) / 1024 / 1024;
            common::info("Dereference bandwidth: %f MiB/s", bandwidth);
            if (duration.count() > 600 * 1000) {
                break;
            }
        }
    });

    // Wait for all threads to finish
    for (int i = 0; i < threads_num; i++) {
        threads[i].join();
    }


    pthread_barrier_destroy(&barrier);
    safe::safe_exit();
    common::info("Test Swap I/O finish");

    return 0;

}