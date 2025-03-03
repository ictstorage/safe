#include <iostream>
#include "net/net_resource.hh"


int main() {
    // Initialize RDMA
    if (net::GlobalNetResource::g_init() != 0) {
        std::cerr << "Failed to initialize RDMA (g_init)" << std::endl;
        return -1;
    }
    std::cout << "RDMA initialized successfully." << std::endl;

    // Here you can add your RDMA test logic

    // Cleanup RDMA resources
    net::GlobalNetResource::g_destroy();
    std::cout << "RDMA destroyed successfully." << std::endl;

    return 0;
}