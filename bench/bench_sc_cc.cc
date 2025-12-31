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
#include "swap/ec_stripe.hh"
#include "swap/microec.hh"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <numeric>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>
#include <thread>
#include <algorithm>

uint64_t cap;
std::atomic<uint64_t> memory_usage(0);

volatile int exit_flag = 0;
std::atomic<int> exit_thread_count{0};

int async = 1;

pthread_barrier_t barrier;

std::atomic<uint64_t> write_count{0};
std::atomic<uint64_t> write_count_sc_async{0};
std::chrono::time_point<std::chrono::system_clock> start_time;
std::vector<std::vector<uint64_t>> l_lats;

void rep_write_func(int tid, int threads_num, int obj_size) {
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
        auto r_obj = farcahes[(i % 3)]->allocate_object_with_rkey(size_class);
        obj r_obj_data {
            obj_size,
            (void *)r_obj.ptr,
            (i % 3), // Remote node
            r_obj.slab->rkey
        };
        r_objs.push_back(r_obj_data);
    }

    struct req_ {
        int returned = 0;
        std::chrono::time_point<std::chrono::system_clock> start_time;
    };
    std::unordered_map<uint64_t, req_> req_table;
    int req_id = 0;

    pthread_barrier_wait(&barrier);
    int onflight = 0;
    for (int i = 0; i < 2000000000; i++) {
        auto cur_time = std::chrono::system_clock::now();
        for (int j = 0; j < 3; j++) {
            auto l_obj = l_objs[(i + j) % l_objs.size()];
            auto r_obj = r_objs[(i + j) % r_objs.size()];

            memset(l_obj.data, 1, l_obj.size);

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
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = (uint64_t)r_obj.data;
            wr.wr.rdma.rkey = r_obj.key;
            wr.wr_id = req_id;
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                common::error("Failed to post send request for valid slab");
                DEBUG_PANIC("Failed to post send request for valid slab");
                return;
            }
        }
        req_table[req_id] = {0, cur_time};
        req_id++;
        onflight += 3;
        if (async) {
            ibv_wc wcs[32];
            int complete_total = 0;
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
                    auto it = req_table.find(wcs[i].wr_id);
                    if (it != req_table.end()) {
                        it->second.returned ++;
                        if (it->second.returned == 3) {
                            auto lat = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now() - it->second.start_time).count();
                            l_lats[tid].push_back(lat);
                            write_count += 1;
                            req_table.erase(it);
                        }
                    } else {
                        common::error("Cannot find req id in req table");
                        DEBUG_PANIC("Cannot find req id in req table");
                    }
                    complete_num++;
                }
                onflight -= complete_num;
                complete_total += complete_num;
            } while (onflight > 32);
            if (exit_flag) {break;}
        } else {
            ibv_wc wcs[1];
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
            } while (onflight > 0);
            write_count += 1;
            if (exit_flag) {
                break;
            }
        }
    }

    pthread_barrier_wait(&barrier);
    safe::safe_mutator_unregister();
}

void rep_func(int tid, int threads_num, int obj_size, int if_record_latency) {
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
        auto r_obj = farcahes[i % 3]->allocate_object_with_rkey(size_class);
        obj r_obj_data {
            obj_size,
            (void *)r_obj.ptr,
            i % 3, // Remote node
            r_obj.slab->rkey
        };
        r_objs.push_back(r_obj_data);
    }

    struct req_ {
        int returned = 0;
        std::chrono::time_point<std::chrono::system_clock> start_time;
    };
    std::unordered_map<uint64_t, req_> req_table;
    int req_id = 0;

    pthread_barrier_wait(&barrier);
    int onflight = 0;
    for (int i = 0; i < 2000000000; i++) {
        auto cur_time = std::chrono::system_clock::now();
        auto l_obj = l_objs[(i) % l_objs.size()];
        auto r_obj = r_objs[(i) % r_objs.size()];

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
        wr.opcode = IBV_WR_RDMA_READ;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)r_obj.data;
        wr.wr.rdma.rkey = r_obj.key;
        wr.wr_id = req_id;
        req_table[req_id] = {0, cur_time};
        req_id++;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            common::error("Failed to post send request for valid slab");
            DEBUG_PANIC("Failed to post send request for valid slab");
            return;
        }
        onflight += 1;
        if (async) {
            ibv_wc wcs[32];
            int complete_total = 0;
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
                    auto it = req_table.find(wcs[i].wr_id);
                    if (it != req_table.end()) {
                        it->second.returned = 1;
                        if (if_record_latency) {
                            auto end_time = std::chrono::system_clock::now();
                            auto lat = std::chrono::duration_cast<std::chrono::nanoseconds>(end_time - it->second.start_time).count();
                            l_lats[tid].push_back(lat);
                        }
                        req_table.erase(it);
                    } else {
                        common::error("Cannot find req id in req table");
                        DEBUG_PANIC("Cannot find req id in req table");
                    }
                    complete_num++;
                }
                onflight -= complete_num;
                complete_total += complete_num;
            } while (onflight > 0);
            write_count += complete_total;
            if (exit_flag) {break;}
        } else {
            ibv_wc wcs[1];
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
            } while (onflight > 0);
            write_count += 1;
            if (exit_flag) {
                break;
            }
        }
    }

    pthread_barrier_wait(&barrier);
    safe::safe_mutator_unregister();
}


void cc_func(int tid, int threads_num, int obj_size, int write, int if_record_latency) {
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
        auto r_obj = farcahes[i % ec::ec_k]->allocate_object_with_rkey(size_class);
        obj r_obj_data {
            obj_size,
            (void *)r_obj.ptr,
            i % ec::ec_k, // Remote node
            r_obj.slab->rkey
        };
        r_objs.push_back(r_obj_data);
    }

    struct req_ {
        int returned = 0;
        std::chrono::time_point<std::chrono::system_clock> start_time;
    };
    std::unordered_map<uint64_t, req_> req_table;
    int req_id = 0;

    pthread_barrier_wait(&barrier);
    int onflight = 0;
    for (int i = 0; i < 2000000000; i++) {
        auto cur_time = std::chrono::system_clock::now();
        auto l_obj = l_objs[(i) % l_objs.size()];
        auto r_obj = r_objs[(i) % r_objs.size()];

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
        if (write) {
            wr.opcode = IBV_WR_RDMA_WRITE;
        } else {
            wr.opcode = IBV_WR_RDMA_READ;
        }
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)r_obj.data;
        wr.wr.rdma.rkey = r_obj.key;
        wr.wr_id = req_id;
        req_table[req_id] = {0, cur_time};
        req_id++;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            common::error("Failed to post send request for valid slab");
            DEBUG_PANIC("Failed to post send request for valid slab");
            return;
        }
        onflight += 1;
        int max_on_flight = write ? 32 : 0;
        if (async) {
            ibv_wc wcs[32];
            int complete_total = 0;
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
                    auto it = req_table.find(wcs[i].wr_id);
                    if (it != req_table.end()) {
                        it->second.returned = 1;
                        if (if_record_latency) {
                            auto end_time = std::chrono::system_clock::now();
                            auto lat = std::chrono::duration_cast<std::chrono::nanoseconds>(end_time - it->second.start_time).count();
                            l_lats[tid].push_back(lat);
                        }
                        req_table.erase(it);
                    } else {
                        common::error("Cannot find req id in req table");
                        DEBUG_PANIC("Cannot find req id in req table");
                    }
                    complete_num++;
                }
                onflight -= complete_num;
                complete_total += complete_num;
            } while (onflight > max_on_flight);
            write_count += complete_total;
            if (exit_flag) {break;}
        } else {
            ibv_wc wcs[1];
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
            } while (onflight > 0);
            write_count += 1;
            if (exit_flag) {
                break;
            }
        }
    }

    pthread_barrier_wait(&barrier);
    safe::safe_mutator_unregister();
}

void cc_d_func(int tid, int threads_num, int obj_size, int if_record_latency) {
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
        auto r_obj = farcahes[i % ec::ec_k]->allocate_object_with_rkey(size_class);
        obj r_obj_data {
            obj_size,
            (void *)r_obj.ptr,
            i % ec::ec_k, // Remote node
            r_obj.slab->rkey
        };
        r_objs.push_back(r_obj_data);
    }

    struct req_ {
        int returned = 0;
        int need = 0;
        std::chrono::time_point<std::chrono::system_clock> start_time;
    };

    std::unordered_map<uint64_t, req_> req_table;
    int req_id = 0;

    pthread_barrier_wait(&barrier);
    int onflight = 0;
    for (int i = 0; i < 2000000000; i++) {
        auto cur_time = std::chrono::system_clock::now();
        if (i % ec::ec_k != 0) {
            auto l_obj = l_objs[(i) % l_objs.size()];
            auto r_obj = r_objs[(i) % r_objs.size()];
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
            wr.opcode = IBV_WR_RDMA_READ;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = (uint64_t)r_obj.data;
            wr.wr.rdma.rkey = r_obj.key;
            wr.wr_id = req_id;
            req_table[req_id] = {0, 1, cur_time};
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                common::error("Failed to post send request for valid slab");
                DEBUG_PANIC("Failed to post send request for valid slab");
                return;
            }
            onflight += 1;
        } else {
            for (int j = 0; j < ec::ec_k; j++) {
                auto l_obj = l_objs[(i + j) % l_objs.size()];
                auto r_obj = r_objs[(i + j) % r_objs.size()];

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
                wr.wr_id = req_id;
                ibv_send_wr *bad_wr = nullptr;
                if (ibv_post_send(qp, &wr, &bad_wr)) {
                    common::error("Failed to post send request for valid slab");
                    DEBUG_PANIC("Failed to post send request for valid slab");
                    return;
                }
                onflight += 1;
            }
            req_table[req_id] = {0, ec::ec_k, cur_time};
            req_id++;
        }

        ibv_wc wcs[ec::ec_k];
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
                auto it = req_table.find(wcs[i].wr_id);
                if (it != req_table.end()) {
                    it->second.returned += 1;
                    if (it->second.returned == it->second.need) {
                        if (if_record_latency) {
                            if (it->second.need == ec::ec_k) {
                                // Do EC
                                auto x = rand() % l_objs.size();
                                u_char *recov[ec::ec_k];
                                u_char *corrupted[1];
                                for (int i = 0, j = 0; i < ec::ec_k; i++) {
                                    if (i == 0) {
                                        // Skip the failed node
                                        corrupted[0] = (u_char *)l_objs[x].data;
                                        continue;
                                    }
                                    recov[j++] = (u_char *)l_objs[(x + i) % l_objs.size()].data;
                                }
                                recov[ec::ec_k - 1] = (u_char *)l_objs[(x + ec::ec_k) % l_objs.size()].data;
                                ec_encode_data(l_objs[x].size, ec::ec_k, 1, ec::g_de_tbls, recov, corrupted);
                            }
                            auto end_time = std::chrono::system_clock::now();
                            auto lat = std::chrono::duration_cast<std::chrono::nanoseconds>(end_time - it->second.start_time).count();
                            l_lats[tid].push_back(lat);
                        }
                        req_table.erase(it);
                        write_count += 1;
                    }
                } else {
                    common::error("Cannot find req id in req table");
                    DEBUG_PANIC("Cannot find req id in req table");
                }
                complete_num++;
            }
            onflight -= complete_num;
        } while (onflight > 0);
        if (exit_flag) {
            break;
        }
    }

    pthread_barrier_wait(&barrier);
    safe::safe_mutator_unregister();
}

void microec_write_func(int tid, int threads_num, int obj_size) {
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
    int size_class = mm::size_map.get_size_class(obj_size / ec::ec_k);
    mm::FarCache *farcahes[ec::ec_m];
    for (int i = 0; i < ec::ec_m; i++) {
        farcahes[i] = new mm::FarCache(mm::size_map.get_size_class_num(), mm::r_pageheaps[i]);
    }
    for (int i = 0; i < 1024; i++){
        auto l_obj = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class);
        obj l_obj_data {
            obj_size / ec::ec_k,
            l_obj.ptr,
            -1, // Local node
            l_obj.lkey // Use index as key
        };
        l_objs.push_back(l_obj_data);
        auto r_obj = farcahes[i % ec::ec_m]->allocate_object_with_rkey(size_class);
        obj r_obj_data {
            obj_size / ec::ec_k,
            (void *)r_obj.ptr,
            i % ec::ec_m, // Remote node
            r_obj.slab->rkey
        };
        r_objs.push_back(r_obj_data);
    }

    pthread_barrier_wait(&barrier);
    int onflight = 0;
    for (int i = 0; i < 2000000000; i++) {
        uint8_t* data[ec::ec_k];
        uint8_t* remote_data[ec::ec_k];
        uint8_t* parity[ec::ec_p];
        uint8_t* remote_parity[ec::ec_p];
        uint64_t lkeys[ec::ec_m];
        uint64_t rkeys[ec::ec_m];
        int nodes_id[ec::ec_m];
        for (int j = 0; j < ec::ec_m; j++) {
            auto l_obj = l_objs[(i + j) % l_objs.size()];
            auto r_obj = r_objs[(i + j) % r_objs.size()];

            memset(l_obj.data, 0, l_obj.size);
            if (j < ec::ec_k) {
                data[j] = (uint8_t*)l_obj.data;
                remote_data[j] = (uint8_t*)r_obj.data;
            } else {
                parity[j - ec::ec_k] = (uint8_t*)l_obj.data;
                remote_parity[j - ec::ec_k] = (uint8_t*)r_obj.data;
            }
            lkeys[j] = l_obj.key;
            rkeys[j] = r_obj.key;
            nodes_id[j] = r_obj.node_id;
        }
        microec::MicroECCodingTask task(data, parity, nodes_id, remote_data, remote_parity, lkeys, rkeys, obj_size / ec::ec_k, ec::ec_k, ec::ec_p);
        task.swap_out();
        // common::info("MicroEC write task %d completed", i);
        write_count += 1;
    }

    pthread_barrier_wait(&barrier);
    safe::safe_mutator_unregister();
}



void sc_write_func(int tid, int threads_num, int obj_size) {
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
    int size_class = mm::size_map.get_size_class(obj_size / ec::ec_k);
    mm::FarCache *farcahes[ec::ec_m];
    for (int i = 0; i < ec::ec_m; i++) {
        farcahes[i] = new mm::FarCache(mm::size_map.get_size_class_num(), mm::r_pageheaps[i]);
    }
    for (int i = 0; i < 1024; i++){
        auto l_obj = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class);
        obj l_obj_data {
            obj_size / ec::ec_k,
            l_obj.ptr,
            -1, // Local node
            l_obj.lkey // Use index as key
        };
        l_objs.push_back(l_obj_data);
        auto r_obj = farcahes[i % ec::ec_m]->allocate_object_with_rkey(size_class);
        obj r_obj_data {
            obj_size / ec::ec_k,
            (void *)r_obj.ptr,
            i % ec::ec_m, // Remote node
            r_obj.slab->rkey
        };
        r_objs.push_back(r_obj_data);
    }

    pthread_barrier_wait(&barrier);
    int onflight = 0;
    for (int i = 0; i < 2000000000; i++) {
        for (int j = 0; j < ec::ec_m; j++) {
            auto l_obj = l_objs[(i + j) % l_objs.size()];
            auto r_obj = r_objs[(i + j) % r_objs.size()];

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
            wr.opcode = IBV_WR_RDMA_WRITE;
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
        }

        if (async) {
            ibv_wc wcs[32];
            int complete_total = 0;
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
                complete_total += complete_num;
            } while (onflight > 32);
            write_count_sc_async += complete_total;
            if (exit_flag) {
                break;
            }
        } else {
            ibv_wc wcs[ec::ec_k];
            do {
                int poll_result = 0;
                int complete_num = 0;
                memset(wcs, 0, sizeof(wcs));
                poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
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
            } while (onflight > 0);
            write_count += 1;
            if (exit_flag) {
                break;
            }
        }
    }

    pthread_barrier_wait(&barrier);
    safe::safe_mutator_unregister();
}


void sc_func(int tid, int threads_num, int obj_size, int if_record_latency, int if_degraded) {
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
    int size_class = mm::size_map.get_size_class(obj_size / ec::ec_k);
    mm::FarCache *farcahes[ec::ec_m];
    for (int i = 0; i < ec::ec_m; i++) {
        farcahes[i] = new mm::FarCache(mm::size_map.get_size_class_num(), mm::r_pageheaps[i]);
    }
    for (int i = 0; i < 1024; i++){
        auto l_obj = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class);
        obj l_obj_data {
            obj_size / ec::ec_k,
            l_obj.ptr,
            -1, // Local node
            l_obj.lkey // Use index as key
        };
        l_objs.push_back(l_obj_data);
        auto r_obj = farcahes[i % ec::ec_k]->allocate_object_with_rkey(size_class);
        obj r_obj_data {
            obj_size / ec::ec_k,
            (void *)r_obj.ptr,
            i % ec::ec_k, // Remote node
            r_obj.slab->rkey
        };
        r_objs.push_back(r_obj_data);
    }
    struct req_ {
        int returned = 0;
        std::chrono::time_point<std::chrono::system_clock> start_time;
    };
    std::unordered_map<uint64_t, req_> req_table;

    pthread_barrier_wait(&barrier);
    int onflight = 0;
    uint64_t req_id = 0;
    for (int i = 0; i < 2000000000; i++) {
        auto start_send_req = std::chrono::system_clock::now();
        for (int j = 0; j < ec::ec_k; j++) {
            auto l_obj = l_objs[(i + j) % l_objs.size()];
            auto r_obj = r_objs[(i + j) % r_objs.size()];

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
            wr.wr_id = req_id;
            req_table[req_id] = {0, start_send_req};
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                common::error("Failed to post send request for valid slab");
                DEBUG_PANIC("Failed to post send request for valid slab");
                return;
            }
            onflight += 1;
        }
        req_id++;

        if (async) {
            ibv_wc wcs[32];
            int complete_total = 0;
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
                    if (if_record_latency || if_degraded) {
                        auto req_id_cur = wcs[i].wr_id;
                        auto cur_returned = req_table[req_id_cur];
                        if(cur_returned.returned == ec::ec_k - 1) {
                            if (if_degraded) {
                                auto x = rand() % l_objs.size();
                                // Do EC
                                u_char *recov[ec::ec_k];
                                u_char *corrupted[1];
                                for (int i = 0, j = 0; i < ec::ec_k; i++) {
                                    if (i == 0) {
                                        // Skip the failed node
                                        corrupted[0] = (u_char *)l_objs[x].data;
                                        continue;
                                    }
                                    recov[j++] = (u_char *)l_objs[(x + i) % l_objs.size()].data;
                                }
                                recov[ec::ec_k - 1] = (u_char *)l_objs[(x + ec::ec_k) % l_objs.size()].data;
                                ec_encode_data(l_objs[x].size, ec::ec_k, 1, ec::g_de_tbls, recov, corrupted);
                            }
                            auto end_time = std::chrono::system_clock::now();
                            auto latency = std::chrono::duration_cast<std::chrono::nanoseconds>(end_time - cur_returned.start_time).count();
                            l_lats[tid].push_back(latency);
                            req_table.erase(req_id_cur);
                        } else {
                            cur_returned.returned += 1;
                            req_table[req_id_cur] = cur_returned;
                        }
                    }
                    complete_num++;
                }
                onflight -= complete_num;
                complete_total += complete_num;
            } while (onflight > 0);
            write_count_sc_async += complete_total;
            if (exit_flag) {
                break;
            }
        } else {
            ibv_wc wcs[ec::ec_k];
            do {
                int poll_result = 0;
                int complete_num = 0;
                memset(wcs, 0, sizeof(wcs));
                poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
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
            } while (onflight > 0);
            write_count += 1;
            if (exit_flag) {
                break;
            }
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
    ec::ec_init();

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
    int sc = 1;
    int rep = 0;
    int microec = 0;

    int write = 0;
    int if_record_latency = !write;
    int if_degraded = 1;

    auto threads_num = safe::test_config.thread_num;
    auto obj_size = safe::test_config.obj_size;
    if (obj_size == 0) {
        common::error("Object size is not set");
        return -1;
    }
    pthread_barrier_init(&barrier, nullptr, threads_num);
    start_time = std::chrono::system_clock::now();

    // Ensure thread-local resources are initialized before starting threads
    // For example, initialize mm::l_thread_slab_cache for each thread if needed
    std::vector<std::thread> threads;
    for (int i = 0; i < threads_num; i++) {
        l_lats.push_back(std::vector<uint64_t>());
        if (sc) {
            if (write) {
                threads.push_back(std::thread([i, threads_num, obj_size]() {
                    sc_write_func(i, threads_num, obj_size);
                }));
            } else {
                threads.push_back(std::thread([i, threads_num, obj_size, if_record_latency, if_degraded]() {
                    sc_func(i, threads_num, obj_size, if_record_latency, if_degraded);
                }));
            }
        } else if (rep) {
            if (write) {
                threads.push_back(std::thread([i, threads_num, obj_size, write, if_record_latency]() {
                    rep_write_func(i, threads_num, obj_size);
                }));
            } else {
                threads.push_back(std::thread([i, threads_num, obj_size, write, if_record_latency]() {
                    rep_func(i, threads_num, obj_size, if_record_latency);
                }));
            }
        } else if (microec) {
            if (write) {
                threads.push_back(std::thread([i, threads_num, obj_size]() {
                    microec_write_func(i, threads_num, obj_size);
                }));
            } else {
                threads.push_back(std::thread([i, threads_num, obj_size, if_record_latency, if_degraded]() {
                    sc_func(i, threads_num, obj_size, if_record_latency, if_degraded);
                }));
            }
        } else {
            threads.push_back(std::thread([i, threads_num, obj_size, write, if_record_latency, if_degraded]() {
                if (if_degraded) {
                    cc_d_func(i, threads_num, obj_size, if_record_latency);
                } else {
                    cc_func(i, threads_num, obj_size, write, if_record_latency);
                }
            }));
        }
    }

    usleep(100000); // Sleep for 100ms to ensure all threads are started
    // Wait for 30s
    uint64_t write_amout = 0;
    while (true) {
        auto cur_time = std::chrono::system_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::seconds>(cur_time - start_time).count();
        if (duration >= 30) {
            if (sc) {
                if (write) {
                    write_amout = write_count_sc_async.load() / ec::ec_m;
                } else {
                    write_amout = write_count_sc_async.load() / ec::ec_k;
                }
            }
            else if (rep) {
                write_amout = write_count.load();
            }
            else if (microec) {
                if (write) {
                    write_amout = write_count.load();
                } else {
                    // Use self-coding read
                }
            } else {
                if (write) {
                    write_amout = (write_count.load() / ec::ec_m) * ec::ec_k;
                } else {
                    write_amout = write_count.load();
                }
            }
            common::info("Read/Write amount: %lu, Throughput: %.2f MB/s",
                         write_amout,
                         (write_amout * obj_size) / (1024.0 * 1024.0 * duration));
            if (if_record_latency) {
                std::vector<uint64_t> lats;
                for (int i = 0; i < threads_num; i++) {
                    lats.insert(lats.end(), l_lats[i].begin(), l_lats[i].end());
                }
                std::sort(lats.begin(), lats.end());
                auto size = lats.size();
                auto mean = std::accumulate(lats.begin(), lats.end(), 0.0) / size;
                // Remove last elements to avoid large latencies affecting std
                auto x = size * 0.01;
                auto new_lats = std::vector<uint64_t>(lats.begin(), lats.end() - x);
                common::info("Latency (us): avg %.2f, std %.2f, p25 %.2f, p75 %.2f, p50 %.2f, p90 %.2f, p99 %.2f, p99.9 %.2f, max %.2f",
                                mean / 1000.0,
                                // Std
                                std::sqrt(std::accumulate(new_lats.begin(), new_lats.end(), 0.0, 
                                    [mean](double acc, double lat) {
                                        return acc + (lat - mean) * (lat - mean);
                                    }) / size) / 1000.0,
                                lats[size / 4] / 1000.0,
                                lats[size * 3 / 4] / 1000.0,
                                lats[size / 2] / 1000.0,
                                lats[size * 9 / 10] / 1000.0,
                                lats[size * 99 / 100] / 1000.0,
                                lats[size * 999 / 1000] / 1000.0,
                                lats[size - 1] / 1000.0);
            }
            break;
        }
        usleep(100000); // Sleep for 100ms
    }

    exit_flag = 1;

    // Wait for all threads to finish
    for (int i = 0; i < threads_num; i++) {
        threads[i].join();
        // common::info("Thread %d finish", i);
    }

    pthread_barrier_destroy(&barrier);
    safe::safe_exit();
    common::info("Test finish");

    return 0;

}
