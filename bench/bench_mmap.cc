#include <iostream>
#include <chrono>
#include <sys/mman.h>
#include <unistd.h>
#include <cstdlib>

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <size_in_bytes>\n";
        return 1;
    }

    size_t size = std::strtoull(argv[1], nullptr, 10);

    auto start = std::chrono::high_resolution_clock::now();
    void* addr = mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
    auto end = std::chrono::high_resolution_clock::now();

    if (addr == MAP_FAILED) {
        perror("mmap");
        return 1;
    }

    std::chrono::duration<double, std::milli> elapsed = end - start;
    std::cout << "mmap " << size << " bytes took " << elapsed.count() << " ms\n";

    munmap(addr, size);
    return 0;
}