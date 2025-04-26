#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "mm/slab.hh"
#include "mm/thread_slab_cache.hh"
#include "mm/mm.hh"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <pthread.h>
#include <thread>
#include <unistd.h>
#include <vector>

pthread_spinlock_t vector_lock;
std::vector<mm::Slab *> slabs;
volatile int stop__ = 0;
std::vector<int> lats;

void thread_local_alloc_worker(mm::PageHeap *pageheap, int thread_id) {
    // Allocate and deallocate memory in a loop
    std::vector<int> l_lats;
    mm::l_thread_slab_cache = new mm::ThreadSlabCache(mm::size_map.get_size_class_num(), pageheap);
    while (!stop__) {
        std::vector<mm::Slab *> l_slabs;
        int alloc_num = rand() % 1000 + 1;
        for (int i = 0; i < alloc_num; i++) {
            auto start = std::chrono::high_resolution_clock::now();
            auto slab = mm::l_thread_slab_cache->allocate_slab(rand() % 6 + 1);
            if (slab == nullptr) {
                printf("Thread %d: Failed to allocate slab\n", thread_id);
                return;
            }
            auto end = std::chrono::high_resolution_clock::now();
            auto lat = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
            l_lats.push_back(lat);
            l_slabs.push_back(slab);
        }

        for (auto slab : l_slabs) {
            pageheap->release_slab(slab);
        }
    }

    pthread_spin_lock(&vector_lock);
    for (auto lat : l_lats) {
        lats.push_back(lat);
    }
    pthread_spin_unlock(&vector_lock);
}


void batch_alloc_worker(mm::PageHeap *pageheap, int thread_id) {
    // Allocate and deallocate memory in a loop
    std::vector<int> l_lats;
    while (!stop__) {
        std::vector<mm::Slab *> l_slabs;
        int alloc_num = rand() % 1000 + 1;
        for (int i = 0; i < alloc_num;) {
            auto batch_num_ = 10;
            mm::Slab *slabs[batch_num_];
            auto start = std::chrono::high_resolution_clock::now();
            uint32_t got = 0;
            pageheap->batch_allocate_small_slabs(batch_num_, 1, &got, slabs);
            auto end = std::chrono::high_resolution_clock::now();
            auto lat = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
            for (int j = 0; j < got; j ++) {
                if (slabs[j] == nullptr) {
                    printf("Thread %d: Failed to allocate slab\n", thread_id);
                    return;
                }
                l_slabs.push_back(slabs[j]);
                l_lats.push_back(lat / batch_num_);
            }
            i += got;
        }

        for (auto slab : l_slabs) {
            pageheap->release_slab(slab);
        }
    }

    pthread_spin_lock(&vector_lock);
    for (auto lat : l_lats) {
        lats.push_back(lat);
    }
    pthread_spin_unlock(&vector_lock);
}

void alloc_worker(mm::PageHeap *pageheap, int thread_id) {
    // Allocate and deallocate memory in a loop
    std::vector<int> l_lats;
    while (!stop__) {
        std::vector<mm::Slab *> l_slabs;
        int alloc_num = rand() % 1000 + 1;
        for (int i = 0; i < alloc_num; i++) {
            auto start = std::chrono::high_resolution_clock::now();
            auto slab = pageheap->allocate_slab(rand() % 6 + 1);
            if (slab == nullptr) {
                printf("Thread %d: Failed to allocate slab\n", thread_id);
                return;
            }
            auto end = std::chrono::high_resolution_clock::now();
            auto lat = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
            l_lats.push_back(lat);
            l_slabs.push_back(slab);
        }

        for (auto slab : l_slabs) {
            pageheap->release_slab(slab);
        }
    }

    pthread_spin_lock(&vector_lock);
    for (auto lat : l_lats) {
        lats.push_back(lat);
    }
    pthread_spin_unlock(&vector_lock);
}

int main(int argc, char *argv[]) {
    auto max_pages_usage = 38 * GiB / mm::page_size_;
    auto max_small_slab_pages = 128;
    auto least_mmap_pages = 2 * MiB / mm::page_size_;
    auto pageheap = new mm::PageHeap(max_pages_usage, max_small_slab_pages, least_mmap_pages, true);

    pthread_spin_init(&vector_lock, PTHREAD_PROCESS_PRIVATE);

    // Start 32 threads with std::thread
    std::vector<std::thread> threads;
    for (int i = 0; i < 32; i++) {
        threads.push_back(std::thread(alloc_worker, pageheap, i));
        // threads.push_back(std::thread(batch_alloc_worker, pageheap, i));
        // threads.push_back(std::thread(thread_local_alloc_worker, pageheap, i));
    }

    usleep(1000 * 1000 * 30);
    stop__ = 1; // Stop all threads

    for (auto &thread : threads) {
        thread.join();
    }

    // Print the mean and p90 p99 latencies
    uint64_t sum = 0;
    for (auto lat : lats) {
        sum += lat;
    }
    double mean = static_cast<double>(sum) / lats.size();
    std::sort(lats.begin(), lats.end());
    double p90 = lats[lats.size() * 0.9];
    double p99 = lats[lats.size() * 0.99];
    printf("Mean latency: %.2f ns\n", mean);
    printf("P90 latency: %.2f ns\n", p90);
    printf("P99 latency: %.2f ns\n", p99);
    printf("Total allocations: %lu\n", lats.size());
}