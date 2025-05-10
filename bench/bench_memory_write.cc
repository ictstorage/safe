#include <iostream>
#include <vector>
#include <chrono>
#include <random>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>

// 1GiB in bytes
constexpr size_t ONE_GIB = 1024 * 1024 * 1024;
constexpr size_t NUM_OPERATIONS = 100000000;

std::vector<char> data_64(64, 'A');
std::vector<char> data_65(65, 'A');

std::mt19937_64 rng(std::chrono::steady_clock::now().time_since_epoch().count());

void* allocate_hugepage_memory(size_t size) {
    void* addr = mmap(nullptr, size, 
                     PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB,
                     -1, 0);
    
    if (addr == MAP_FAILED) {
        std::cerr << "Failed to allocate huge pages, falling back to regular pages" << std::endl;
        addr = mmap(nullptr, size, 
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS,
                   -1, 0);
        
        if (addr == MAP_FAILED) {
            std::cerr << "Failed to allocate memory" << std::endl;
            exit(1);
        }
    }
    
    return addr;
}

void run_benchmark(void* memory, const std::vector<char>& data, const std::string& test_name) {
    std::uniform_int_distribution<size_t> dist(0, ONE_GIB - data.size());
    
    auto start_time = std::chrono::high_resolution_clock::now();
    
    for (size_t i = 0; i < NUM_OPERATIONS; ++i) {
        size_t offset = dist(rng);
        memcpy(static_cast<char*>(memory) + offset, data.data(), data.size());
    }
    
    auto end_time = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end_time - start_time).count();
    
    double seconds = duration / 1000000.0;
    double ops_per_second = NUM_OPERATIONS / seconds;
    double bandwidth_MB_per_second = (NUM_OPERATIONS * data.size()) / (seconds * 1024 * 1024);
    
    std::cout << "=== " << test_name << " ===" << std::endl;
    std::cout << "Total time: " << seconds << " seconds" << std::endl;
    std::cout << "Operations: " << ops_per_second << " ops/second" << std::endl;
    std::cout << "Bandwidth: " << bandwidth_MB_per_second << " MB/s" << std::endl;
    std::cout << std::endl;
}

int main() {
    std::cout << "Allocating 1GiB of huge page memory..." << std::endl;
    void* memory_64 = allocate_hugepage_memory(ONE_GIB);
    void* memory_65 = allocate_hugepage_memory(ONE_GIB);
    
    run_benchmark(memory_64, data_64, "64-byte writes");
    
    run_benchmark(memory_65, data_65, "65-byte writes");
    
    munmap(memory_64, ONE_GIB);
    munmap(memory_65, ONE_GIB);
    
    return 0;
}