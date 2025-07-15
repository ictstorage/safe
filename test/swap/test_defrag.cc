/*
 * Test for defragmentation of remote memory
 * This test will create a set of slabs, fill them with data, and then perform defragmentation
 * to ensure that the data is compacted and holes are removed.
 */

#include "api/api.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/evicting.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "safe_config.hh"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <thread>

uint64_t cap;
std::atomic<uint64_t> memory_usage(0);

volatile int exit_flag = 0;
std::atomic<int> exit_thread_count{0};


pthread_barrier_t barrier;

struct Obj {
    safe::RemotablePointer *rp;
    int size;
};

std::atomic<uint64_t> dereference_count{0};
std::atomic<uint64_t> dereference_object_amount{0};
std::chrono::time_point<std::chrono::system_clock> start_time;

void test_func(int tid, int threads_num, int obj_size) {
    pthread_barrier_wait(&barrier);
    safe::safe_mutator_register();
    if (tid == 0) {
        start_time = std::chrono::system_clock::now();
    }
    pthread_barrier_wait(&barrier);

    int obj_nums = ((4 * GiB) / obj_size) / threads_num;
    std::vector<struct safe::RemotablePointer*> object_ptrs;
    for (int i = 0; i < obj_nums; i++) {
        // Allocate an object
        auto obj = safe::salloc(obj_size);
        if (obj == nullptr) {
            common::error("Object allocation failed");
            return;
        }
        object_ptrs.push_back(obj);
    }
    pthread_barrier_wait(&barrier);
    if (tid == 0) {
        safe::start_eval(); // Used for breakdown and analysis
        start_time = std::chrono::system_clock::now();
    }

    // Start the test
    while(exit_flag == 0) {
        // Randomly dereference an object
        int idx = rand() % obj_nums;
        auto ptr = object_ptrs[idx];
        if (ptr != nullptr) {
            // Reference the object
            auto obj = ptr;
            auto ptr = obj->dereference();
            // Check if object value is the RemotablePointer address
            auto content = *reinterpret_cast<uint64_t*>(ptr);
            if (content != reinterpret_cast<uint64_t>(obj)) {
                common::error("Object value is not the RemotablePointer address, value: %p, address: %p, size class: %d", content, reinterpret_cast<uint64_t>(obj), obj->get_size_class());
                DEBUG_PANIC("Object value is not the RemotablePointer address");
                // return;
            }
            obj->cancel_dereference();
            dereference_count++;
        }
    }
    pthread_barrier_wait(&barrier);
    safe::safe_mutator_unregister();
}

// Use 1GiB local memory
int main(int argc, char **argv) {
    safe::safe_init(argc, argv);
    cap = safe::safe_get_capacity();

    auto threads_num = safe::test_config.thread_num;
    auto obj_size = safe::test_config.obj_size;
    if (obj_size == 0) {
        common::error("Object size is not set");
        return -1;
    }

    pthread_barrier_init(&barrier, nullptr, threads_num);

    // Start threads to test
    std::vector<std::thread> threads;
    for (int i = 0; i < threads_num; i++) {
        threads.push_back(std::thread(test_func, i, threads_num, obj_size));
    }

    volatile int reporter_termination = 0;

    // Start a thread to report memory usage
    std::thread reporter([&reporter_termination]() {
        while (reporter_termination == 0) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            safe::report_memory_statistics();
            if (dereference_count.load() == 0) {
                continue;
            }
            common::info("Dereference %lu objects", dereference_count.load());
            auto cur = std::chrono::system_clock::now();
            auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(cur - start_time);
            // Calculate the dereference bandwidth
            auto bandwidth = (((double)dereference_count * 1000) / duration.count()) / 1000;
            common::info("Dereference throughput: %f kops", bandwidth);
            mm::l_pageheap->print_breakdown();
            if (duration.count() > 60 * 1000) {
                common::info("[FINAL] Throughput: %f kops", bandwidth);
                mm::dump_evicting_breakdown();
                safe::dump_breakdown();
                exit_flag = 1;
                mm::Evicting::terminate();
                mm::RemoteMemoryCompaction::terminate();
                usleep(1000);
                mm::statistics_remote_usage_lists();
                break;
            }
        }
    });

    // Wait for all threads to finish
    for (int i = 0; i < threads_num; i++) {
        threads[i].join();
        common::info("Thread %d finish", i);
    }

    reporter_termination = 1;
    reporter.join();

    pthread_barrier_destroy(&barrier);
    safe::safe_exit();
    common::info("Test finish");

    return 0;

}
