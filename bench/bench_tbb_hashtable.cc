#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <new>
#include <numeric>
#include "algorithm"
#include <ostream>
#include <iostream>
#include <thread>
#include <vector>
#include "common/concurrent_map.hh"



std::mutex mtx;
std::vector<int> lats_insert;
std::vector<int> lats_find;

void test_concurrent_map() {
    common::ConcurrentMap<uint64_t, uint64_t> map;
    const int num_threads = 32;
    std::vector<std::thread> threads;

    for (int i = 0; i < num_threads; ++i) {
        threads.emplace_back([&map, i]() {
            std::vector<int> local_lats_insert;
            std::vector<int> local_lats_find;
            for (int j = 0; j < 2750720; ++j) {
                auto start_loop = std::chrono::high_resolution_clock::now();
                // while (true) {
                //     auto end_loop = std::chrono::high_resolution_clock::now();
                //     auto elapsed_us = std::chrono::duration_cast<std::chrono::nanoseconds>(end_loop - start_loop).count();
                //     if (elapsed_us > 10000) {
                //         break;
                //     }
                // }
                uint64_t key = i * 10000000 + (j % 10000000);
                uint64_t value = 123;
                auto start = std::chrono::high_resolution_clock::now();
                map.insert(key, value);
                auto end_insert = std::chrono::high_resolution_clock::now();
                uint64_t value_get = 0;
                auto x = map.find(key, value_get);
                map.remove(key);
                auto end_find = std::chrono::high_resolution_clock::now();

                if (x == 0) {
                    std::cout << "key not found: " << key << std::endl;
                }
                auto duration_insert = std::chrono::duration_cast<std::chrono::nanoseconds>(end_insert - start).count();
                auto duration_find = std::chrono::duration_cast<std::chrono::nanoseconds>(end_find - end_insert).count();
                local_lats_insert.push_back(duration_insert);
                local_lats_find.push_back(duration_find);
            }

            std::lock_guard<std::mutex> lock(mtx);
            lats_insert.insert(lats_insert.end(), local_lats_insert.begin(), local_lats_insert.end());
            lats_find.insert(lats_find.end(), local_lats_find.begin(), local_lats_find.end());
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    // Print mean, P50, P90, P99 for insert and find latencies
    auto mean_insert = std::accumulate(lats_insert.begin(), lats_insert.end(), 0.0) / lats_insert.size();
    for (auto l : lats_insert) {
        // std::cout << "Insert Lat : " << l << std::endl;
    }
    auto mean_find = std::accumulate(lats_find.begin(), lats_find.end(), 0.0) / lats_find.size();
    std::sort(lats_insert.begin(), lats_insert.end());
    std::sort(lats_find.begin(), lats_find.end());
    auto p50_insert = lats_insert[lats_insert.size() * 0.5];
    auto p90_insert = lats_insert[lats_insert.size() * 0.9];
    auto p99_insert = lats_insert[lats_insert.size() * 0.99];
    auto p50_find = lats_find[lats_find.size() * 0.5];
    auto p90_find = lats_find[lats_find.size() * 0.9];
    auto p99_find = lats_find[lats_find.size() * 0.99];
    auto p9999_insert = lats_insert[lats_insert.size() * 0.999];
    std::cout << "Insert Latency: Mean: " << mean_insert << " ns, P50: " << p50_insert
              << " ns, P90: " << p90_insert << " ns, P99: " << p99_insert << " ns" << std::endl;
    std::cout << "Find Latency: Mean: " << mean_find << " ns, P50: " << p50_find
                << " ns, P90: " << p90_find << " ns, P99: " << p99_find << " ns" << std::endl;
    // Dump the left elements in the map
    // std::cout << "Remaining elements in reverse_pointer_map: " << map.size() << std::endl;
    // for (const auto& pair : map.reverse_pointer_map) {
    //     std::cout << "Key: " << pair.first << ", Value: " << pair.second << std::endl;
    // }
}

int main() {
    test_concurrent_map();
    return 0;
}