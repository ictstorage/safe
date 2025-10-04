/*
    Bench RDMA write
    1. Sync write + Thread Num: 1, 2, 4, 8, 16, 24
    2. Async write + Thread Num: 1, 2, 4, 8, 16, 24
    Get Throughput
*/
// Test the performance of self-coding and cross-coding
// using the different object size

#include "api/api.hh"
#include "api/pointer.hh"
#include "common/debug_info.hh"
#include "mm/evicting.hh"
#include "mm/far_cache.hh"
#include "mm/mm.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "net/net_resource.hh"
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

std::atomic<uint64_t> write_count{0};
std::chrono::time_point<std::chrono::system_clock> start_time;
int async = 0; // 0: sync, 1: async

void test_func(int tid, int threads_num, int obj_size) {
    pthread_barrier_wait(&barrier);
    safe::safe_mutator_register();
    if (tid == 0) {
        start_time = std::chrono::system_clock::now();
    }
    pthread_barrier_wait(&barrier);

    int obj_nums = ((4 * GiB) / obj_size) / threads_num;

    // Allocate 1024 objects, and do rma one by one
    struct obj {
        int size;
        void *data;
        int node_id;
        uint64_t key;
    };
    std::vector<obj> l_objs;
    std::vector<obj> r_objs;
    int size_class = mm::size_map.get_size_class(obj_size);
    mm::FarCache *farcahes[ec::ec_m];
    for (int i = 0; i < ec::ec_m; i++) {
        farcahes[i] = new mm::FarCache(mm::size_map.get_size_class_num(), mm::r_pageheaps[i]);
    }
    for (int i = 0; i < 1024; i++){
        auto l_obj = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class);
        obj l_obj_data {
            obj_size,
            l_obj.ptr,
            -1, // Local node
            l_obj.lkey // Use index as key
        };
        l_objs.push_back(l_obj_data);
        auto r_obj = farcahes[0]->allocate_object_with_rkey(size_class);
        obj r_obj_data {
            obj_size,
            (void *)r_obj.ptr,
            0, // Remote node
            r_obj.slab->rkey
        };
        r_objs.push_back(r_obj_data);
    }

    pthread_barrier_wait(&barrier);
    int onflight = 0;
    for (int i = 0; i < 2000000000; i++) {
        auto l_obj = l_objs[i % l_objs.size()];
        auto r_obj = r_objs[i % r_objs.size()];

        memset(l_obj.data, 0, l_obj.size);

        auto qp = net::tl_net_res->rcs[r_obj.node_id]->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)l_obj.data;
        sge.length = l_obj.size;
        sge.lkey = l_obj.key;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        // wr.opcode = IBV_WR_RDMA_WRITE;
        wr.opcode = IBV_WR_RDMA_READ;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)r_obj.data;
        wr.wr.rdma.rkey = r_obj.key;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            common::error("Failed to post send request for valid slab");
            DEBUG_PANIC("Failed to post send request for valid slab");
            return;
        }
        onflight += 1;

        if (async) {
            ibv_wc wcs[32];
            do {
                int poll_result = 0;
                int complete_num = 0;
                memset(wcs, 0, sizeof(wcs));
                poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 32, wcs);
                if (poll_result < 0) {
                    common::error("Failed to poll send cq");
                    DEBUG_PANIC("Failed to poll send cq");
                    return;
                }
                for (int i = 0; i < poll_result; i++) {
                    if (wcs[i].status != IBV_WC_SUCCESS) {
                        common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                        exit(1);
                    }
                    complete_num++;
                }
                onflight -= complete_num;
                write_count += complete_num;
            } while (onflight >= 32);
        } else {
            // Poll send cq for completion
            ibv_wc wc;
            memset(&wc, 0, sizeof(wc));
            int poll_result = 0;
            do {
                poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc);
                if (poll_result < 0) {
                    common::error("Failed to poll send cq");
                    DEBUG_PANIC("Failed to poll send cq");
                    return;
                }
            } while (poll_result == 0 || wc.status != IBV_WC_SUCCESS);
            write_count += 1;
        }
        if (exit_flag) {
            break;
        }
    }

    pthread_barrier_wait(&barrier);
    safe::safe_mutator_unregister();
}

// Use 1GiB local memory
int main(int argc, char **argv) {
    auto config = new safe::SafeConfig(argc, argv);
    net::GlobalNetResource::g_init();
    auto l_capacity = config->max_pages_usage_local;

    mm::l_pageheap = new mm::PageHeap(l_capacity, config->max_small_slab_pages, config->least_mmap_pages);
    int remote_nodes_num = net::g_net_res->remote_ips.size();
    auto r_capacity_per_node= config->max_pages_usage_remote / remote_nodes_num;
    if (config->least_register_mem_size % mm::page_size_ != 0) {
        DEBUG_PANIC("Least register memory size should be multiple of page size");
    }
    for (int i = 0; i < remote_nodes_num; i++) {
        mm::r_pageheaps.push_back(new mm::PageHeap(r_capacity_per_node, config->max_small_slab_pages, config->least_register_mem_size / mm::page_size_, false, i));
    }

    cap = safe::safe_get_capacity();

    auto threads_num = safe::test_config.thread_num;
    auto obj_size = safe::test_config.obj_size;
    if (obj_size == 0) {
        common::error("Object size is not set");
        return -1;
    }
    pthread_barrier_init(&barrier, nullptr, threads_num);
    start_time = std::chrono::system_clock::now();

    // Start threads to test
    std::vector<std::thread> threads;
    for (int i = 0; i < threads_num; i++) {
        threads.push_back(std::thread(test_func, i, threads_num, obj_size));
    }

    usleep(100000); // Sleep for 100ms to ensure all threads are started
    // Wait for 30s
    uint64_t write_amout = 0;
    while (true) {
        auto cur_time = std::chrono::system_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::seconds>(cur_time - start_time).count();
        if (duration >= 30) {
            write_amout = write_count.load();
            common::info("Read/Write amount: %lu, Throughput: %.2f MB/s",
                         write_amout,
                         (write_amout * obj_size) / (1024.0 * 1024.0 * duration));
            break;
        }
        usleep(100000); // Sleep for 100ms
    }

    exit_flag = 1;

    // Wait for all threads to finish
    for (int i = 0; i < threads_num; i++) {
        threads[i].join();
        common::info("Thread %d finish", i);
    }

    pthread_barrier_destroy(&barrier);
    safe::safe_exit();
    common::info("Test finish");

    return 0;

}
