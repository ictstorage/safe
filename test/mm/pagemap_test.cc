#include <iostream>
#include "mm/mm.hh"
#include "mm/pagemap.hh"

int main() {
    {
        PageMap pm(20, 15, 256);
        uint64_t key = static_cast<uint64_t>(0xABCDEF) << mm::page_shift_, val = 12345, result = 0;
        pm.insert(key, val);
        bool found = pm.get(key, result);
        if (!found || result != val) {
            std::cerr << "InsertAndGet test failed" << std::endl;
            return 1;
        }
        std::cout << "InsertAndGet test passed" << std::endl;
    }

    {
        PageMap pm(20, 15, 256);
        pm.insert(0x1000UL << mm::page_shift_, 111);
        pm.insert(0x1001UL << mm::page_shift_, 222);
        uint64_t neighbor = 0;
        bool found = pm.find_left_neighborhood(0x1001UL << mm::page_shift_, &neighbor);
        if (!found || neighbor != 111ULL) {
            std::cerr << "FindLeftNeighborhood test failed" << std::endl;
            return 1;
        }
        std::cout << "FindLeftNeighborhood test passed" << std::endl;
    }

    {
        PageMap pm(20, 15, 256);
        pm.insert(0x1000ULL << mm::page_shift_, 333);
        pm.insert(0x2001UL << mm::page_shift_, 444);
        uint64_t neighbor = 0;
        bool found = pm.find_right_neighborhood(0x2000UL << mm::page_shift_, &neighbor);
        if (!found || neighbor != 444ULL) {
            std::cerr << "FindRightNeighborhood test failed" << std::endl;
            return 1;
        }
        std::cout << "FindRightNeighborhood test passed" << std::endl;
    }

    std::cout << "All tests passed." << std::endl;
    return 0;
}
