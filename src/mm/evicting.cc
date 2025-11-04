#include "mm/evicting.hh"
#include "api/api.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/far_cache.hh"
#include "mm/global_slab_cache.hh"
#include "mm/page.hh"
#include "mm/remote_slabs_list.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include "mm/mm.hh"
#include "net/net_resource.hh"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <isa-l/erasure_code.h>
#include <pthread.h>
#include <sys/types.h>
#include <tbb/tbb_machine.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>
#include "swap/ec_stripe.hh"

namespace mm {

int border_size_class_ = 1000;
int min_evicting_size_class_ = 0;
thread_local uint64_t debug_req_num = 0;
thread_local uint64_t debug_poll_num = 0;
thread_local uint64_t debug_on_going_stripe = 0;
thread_local uint64_t debug_done_stripe = 0;

std::atomic<uint64_t> debug_evict_used{0};

std::atomic<uint64_t> debug_evict_alloc_num{0};
uint64_t debug_get_evict_alloc_num() {
    return debug_evict_alloc_num.load();
}

std::atomic<uint64_t> debug_evict_slab_num{0};
uint64_t debug_get_evict_slab_num() {
    return debug_evict_slab_num.load();
}

std::atomic<uint64_t> debug_evict_release_slab_num{0};
uint64_t debug_get_evict_release_slab_num() {
    return debug_evict_release_slab_num.load();
}

std::atomic<uint64_t> debug_remove_slab_num{0};
uint64_t debug_get_remove_slab_num() {
    return debug_remove_slab_num.load();
}

std::atomic<uint64_t> evict_amount{0};
std::atomic<uint64_t> evict_time{0};
uint64_t get_evict_amount() {
    return evict_amount.load();
}
uint64_t get_evict_time() {
    return evict_time.load();
}

thread_local int on_flight_reqs = 0;
int max_on_flight_reqs = 32;
// int max_on_flight_reqs = 0;
thread_local uint64_t wr_id_start = 333000000;
thread_local uint64_t slab_task_id_start = 0;
struct SelfCodingObjTask {
    safe::RemotablePointer *rp = nullptr;
    uint64_t rp_e_content;
    ec::stripe_id_t stripe_id;
    uint64_t slab_task_id;
    Slab *remote_slabs[ec::ec_m];
    uint64_t remote_slab_id[ec::ec_m];
    int idx;
    int return_reqs_num = 0;
};

struct SelfCodingSlabTask {
    uint64_t slab_task_id;
    Slab *local_slab;
    int remain_reqs_num = 0;
};

struct CrossCodingObjTask {
    safe::RemotablePointer *rp = nullptr;
    uint64_t rp_e_content;
    uint64_t slab_id;
    int node_id;
    int idx;
};

struct StripePacker {
    ec::SlabStripe *stripe = nullptr;
    int size_class = 0;// size class of object, not split
    int remain_reqs_num = 0;
};

struct CrossCodingSlabTask {
    Slab *local_slabs[ec::ec_m];
    Slab *remote_slabs[ec::ec_m];
    uint64_t remote_slab_id[ec::ec_m];
    int remain_reqs_num = 0;
    int size_class;
    std::vector<CrossCodingObjTask> obj_tasks;
    ec::stripe_id_t stripe_id;
    ec::SlabStripe *stripe = nullptr;
};

thread_local std::unordered_map<uint64_t, CrossCodingSlabTask*> cross_slab_task_map;
thread_local std::unordered_map<uint64_t, SelfCodingObjTask*> wrid_task_map;
thread_local std::unordered_map<uint64_t, SelfCodingSlabTask> slab_task_map;
// Once all objects are written, we need to convert all Slab Status to REMOTE
thread_local std::unordered_map<ec::stripe_id_t, StripePacker> stripe_id_to_remain_reqs_num_map;
thread_local int current_size_class = 0;

void evict_config(int border_size, int min_evicting_size) {
    auto largest_size_class = size_map.get_size_class_num() - 1;
    auto largest_size = size_map.class_to_size(largest_size_class);
    if (border_size > largest_size) {
        border_size_class_ = largest_size_class + 1;
    } else {
        border_size_class_ = size_map.get_size_class(border_size);
    }
    min_evicting_size_class_ = size_map.get_size_class(min_evicting_size);
}

int if_use_sc_async = 1;
int aync_boder = 0;
int if_non_ft = 0;
int if_rep = 0;

CodingMethod coding_method(int size_class) {
    if (if_non_ft) {
        return CodingMethod::NON_FT;
    } else if (if_rep) {
        return CodingMethod::REP3;
    }
    if (size_class < border_size_class_) {
        if (safe::get_granularity() == safe::object_granularity) {
            return CodingMethod::CROSS_CODING;
            // return CodingMethod::CROSS_CODING_ASYNC;
        } else {
            return CodingMethod::CROSS_CODING;
        }
    }
    if (if_use_sc_async) {
        return CodingMethod::SELF_CODING_ASYNC;
    } else {
        return CodingMethod::SELF_CODING;
    }
}
#if (BREAKDOWN_EVICTING)
    struct EvictingTimeCosumption {
        uint64_t wait_filtering = 0;
        uint64_t evicting_cold_slabs = 0;
        uint64_t evicting_non_cold_slabs = 0;
    };
    std::vector<EvictingTimeCosumption> evicting_time_consumptions_per_thread;

    struct EvictingSlabsBreakdown {
        uint64_t get_evicting_slab = 0;
        uint64_t allocate_remote_slab = 0;
        uint64_t set_pointer_evicting = 0;
        uint64_t send_data_reqs = 0;
        uint64_t do_ec = 0;
        uint64_t wait_data_reqs = 0;
        uint64_t transfer_parity = 0;
        uint64_t set_pointer_remote = 0;
        uint64_t release_local_slab = 0;
    };
    std::vector<EvictingSlabsBreakdown>* evicting_slabs_breakdown_per_thread;
    thread_local EvictingSlabsBreakdown cur_breakdown;

    volatile int evicting_breakdown_stop__ = 0;
    std::atomic<int> evicting_breakdown_thread_id_getter{0};
    thread_local int evicting_breakdown_thread_id = -1;
    int evicting_breakdown_thread_num;
#endif

void global_init_evicting(int thread_num, int min_evicting_size, int border_size) {
    // Set the border size and min evicting size
    evict_config(border_size, min_evicting_size);
    #if (BREAKDOWN_EVICTING)
        #if (BREAKDOWN_EXP)
            DEBUG_PANIC("Turn off BREAKDOWN_EXP if you want to use BREAKDOWN_EVICTING");
        #endif
        evicting_breakdown_thread_num = thread_num;
        evicting_time_consumptions_per_thread.resize(thread_num);
        // Memset to 0
        for (int i = 0; i < thread_num; i++) {
            auto &time_consumption = evicting_time_consumptions_per_thread[i];
            memset(&time_consumption, 0, sizeof(EvictingTimeCosumption));
        }
        evicting_slabs_breakdown_per_thread = new std::vector<EvictingSlabsBreakdown>[thread_num];
    #endif
}

void thread_init_evicting() {
    #if (BREAKDOWN_EVICTING)
        evicting_breakdown_thread_id = evicting_breakdown_thread_id_getter.fetch_add(1);
    #endif
}

void dump_evicting_breakdown() {
    #if (BREAKDOWN_EVICTING)
        evicting_breakdown_stop__ = 1;
        usleep(1000 * 1000);
        // Add up evicting time consumption
        EvictingTimeCosumption total_time_consumption;
        for (int i = 0; i < evicting_breakdown_thread_num; i++) {
            auto &time_consumption = evicting_time_consumptions_per_thread[i];
            total_time_consumption.wait_filtering += time_consumption.wait_filtering;
            total_time_consumption.evicting_cold_slabs += time_consumption.evicting_cold_slabs;
            total_time_consumption.evicting_non_cold_slabs += time_consumption.evicting_non_cold_slabs;
        }
        common::info("Evicting time consumption: wait_filtering: %lu, evicting_cold_slabs: %lu, evicting_non_cold_slabs: %lu",
            total_time_consumption.wait_filtering, total_time_consumption.evicting_cold_slabs, total_time_consumption.evicting_non_cold_slabs);
        // Open file for writing
        common::info("Dumping evicting breakdown");
        FILE *fp = fopen("evicting_breakdown.txt", "w");
        if (fp == nullptr) {
            common::error("Failed to open file for writing");
            return;
        }

        // Write breakdown data to file
        int line_total = 0;
        int line_written = 0;
        for (int i = 0; i < evicting_breakdown_thread_num; i++) {
            line_total += evicting_slabs_breakdown_per_thread[i].size();
        }
        for (int i = 0;; i ++) {
            auto done = 0;
            for (int j = 0; j < evicting_breakdown_thread_num; j++) {
                if (i >= evicting_slabs_breakdown_per_thread[j].size()) {
                    done ++;
                    continue;
                }
                auto breakdown = evicting_slabs_breakdown_per_thread[j][i];
                fprintf(fp, "%lu %lu %lu %lu %lu %lu %lu %lu %lu\n", breakdown.get_evicting_slab,
                    breakdown.allocate_remote_slab, breakdown.set_pointer_evicting, breakdown.send_data_reqs,
                    breakdown.do_ec, breakdown.wait_data_reqs, breakdown.transfer_parity, breakdown.set_pointer_remote,
                    breakdown.release_local_slab);
                line_written ++;
                if (line_written % 100000 == 0) {
                    common::info("Dumping evicting breakdown, %d/%d", line_written, line_total);
                }
            }
            if (done == evicting_breakdown_thread_num) {
                break;
            }
        }
        fclose(fp);
        common::info("Dumped evicting breakdown");
        exit(0);
    #endif
}

thread_local Evicting *evicting_instance = nullptr;
volatile int evicting_termination = 0;

void wait_all_evicting_reqs_complete(int size_class) {
    auto coding_method_ = coding_method(current_size_class);
    if (coding_method_ != CodingMethod::SELF_CODING_ASYNC && coding_method_ != CodingMethod::CROSS_CODING_ASYNC && coding_method_ != CodingMethod::NON_FT) {
        return;
    }

    if (evicting_instance != nullptr) {
        evicting_instance->wait_all_reqs_complete();
    }
}

void Evicting::evicting_execute() {
    safe::safe_mutator_register(1);
    thread_init_evicting();
    int max_batch_num_ = 256;
    evicting_instance = new Evicting(max_batch_num_);
    for (int i = 0; i < ec::ec_p; i++) {
        auto slab = l_pageheap->allocate_slab(size_map.class_to_pages(size_map.get_size_class_num() - 1));
        if (slab == nullptr) {
            common::error("Failed to allocate parity slab");
            DEBUG_PANIC("Failed to allocate parity slab");
            exit(1);
        }
        evicting_instance->parity_slabs[i] = slab;
    }

    auto fn = std::function<void(int)>(static_cast<void(*)(int)>(wait_all_evicting_reqs_complete));
    for (int i = 0; i < ec::ec_m; i++) {
        evicting_instance->far_cache[i] = new FarCache(size_map.get_size_class_num(), r_pageheaps[i], 16 * MiB, 1, fn);
    }

    while (!evicting_termination) {
        #if (BREAKDOWN_EVICTING)
            auto start_loop= std::chrono::high_resolution_clock::now();
        #endif
        // Iterate all size classes from large to small
        auto used_page_ratio = l_pageheap->get_used_page_ratio();
        if (used_page_ratio < THRESHOLD) {
            // If free page ratio is low, sleep for a while
            // usleep(100);
            continue;
        }
        int evicted_pages_amount = 0;
        // auto evicted_pages_amount = evicting_instance->evict_cold_slabs(min_evicting_size_class);
        auto cur_time = std::chrono::high_resolution_clock::now();
        for (int i = size_map.get_size_class_num() - 1; i >= min_evicting_size_class_; i--) {
            auto evicted_pages = evicting_instance->evicting_one_size_class(i);
            // common::info("Evict %d", evicted_pages);
            evicted_pages_amount += evicted_pages;
            if (evicting_termination) {
                safe::safe_mutator_unregister();
                return;
            }
        }
        auto end_time = std::chrono::high_resolution_clock::now();
        auto evcit_dur = std::chrono::duration_cast<std::chrono::nanoseconds>(end_time - cur_time).count();
        evict_amount.fetch_add((uint64_t)evicted_pages_amount * mm::page_size_);
        evict_time.fetch_add(evcit_dur);

        #if (BREAKDOWN_EVICTING)
            auto end_evicting_cold_slabs= std::chrono::high_resolution_clock::now();
            auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_evicting_cold_slabs - start_loop);
            auto &time_consumption = evicting_time_consumptions_per_thread[evicting_breakdown_thread_id];
            if (evicted_pages_amount > 0) {
                time_consumption.evicting_cold_slabs += duration.count();
            } else {
                time_consumption.wait_filtering += duration.count();
            }
        #endif
        used_page_ratio = l_pageheap->get_used_page_ratio();
        if (evicted_pages_amount < (128 * KiB / page_size_) && used_page_ratio > 0.95) {
            // Start evicting non-cold slabs
            #if (BREAKDOWN_EVICTING)
                auto start_evicting_non_cold_slabs= std::chrono::high_resolution_clock::now();
            #endif
            for (int i = size_map.get_size_class_num() - 1; i >= min_evicting_size_class_; i--) {
                evicting_instance->evict_non_cold_slabs(i);
            }
            #if (BREAKDOWN_EVICTING)
                auto end_evicting_non_cold_slabs= std::chrono::high_resolution_clock::now();
                auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_evicting_non_cold_slabs - start_loop);
                auto &time_consumption = evicting_time_consumptions_per_thread[evicting_breakdown_thread_id];
                time_consumption.evicting_non_cold_slabs += duration.count();
            #endif
        }
    }
    safe::safe_mutator_unregister();
}

void Evicting::non_ft_evict_async(Slab **local_slabs, int slab_num) {
    int size_class = local_slabs[0]->get_size_class();
    debug_evict_slab_num += local_slabs[0]->get_num_pages() * slab_num;
    // Allocate remote slabs
    Slab *remote_slabs[slab_num];
    uint64_t remote_slab_id[slab_num];
    auto page_num = local_slabs[0]->get_num_pages();
    Slab *slabs[slab_num];

    for (int i = 0; i < slab_num; i++) {
        slabs[i] = local_slabs[i];
    }

    CrossCodingSlabTask *slab_task = new CrossCodingSlabTask();
    slab_task->size_class = size_class;

    // Allocate remote slabs
    for (int i = 0; i < slab_num; i++) {
        auto remote_slab = evicting_instance->far_cache[i]->allocate_slab(local_slabs[0]->get_size_class(), 1);
        if (remote_slab == nullptr) {
            common::error("Failed to allocate remote slab from node id: %d, ip: %s", i, net::g_net_res->remote_ips[i].c_str());
            DEBUG_PANIC("Failed to allocate remote slab");
            exit(1);
        }
        auto r_slab_id = get_new_remote_slab_id();
        add_slab_to_map(r_slab_id, remote_slab);
        remote_slabs[i] = remote_slab;
        remote_slab_id[i] = r_slab_id;
        slab_task->remote_slabs[i] = remote_slab;
        slab_task->remote_slab_id[i] = r_slab_id;
    }

    auto stp_ = new ec::SlabStripe(ec::ec_m, remote_slabs);
    for (int i = 0; i < slab_num; i ++) {
        remote_slabs[i]->set_stripe((uint64_t*)stp_);
    }

    // Set E bit to slabs
    auto data_slab_num = slab_num;
    auto object_num = size_map.get_object_num_per_slab(size_class);
    std::vector<safe::RemotablePointer*> rps;
    rps.resize(object_num * data_slab_num);

    slab_task->remain_reqs_num = data_slab_num;
    slab_task->stripe_id = stp_->get_stripe_id();
    slab_task->stripe = stp_;
    for (int i = 0; i < data_slab_num; i++) {
        slab_task->local_slabs[i] = local_slabs[i];
        auto slab = slabs[i];
        for (int j = 0; j < object_num; j++) {
            if (slab->test_slot(j) == 0) {
                rps[i * object_num + j] = nullptr;
                continue;
            }
            // Get RemotablePointer from reverse_pointer_map
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
            uint64_t obj_content = *(uint64_t*)obj_addr;
            auto rp_from_objmeta = reinterpret_cast<safe::RemotablePointer*>(obj_content);
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                auto it = safe::reverse_pointer_map.find(obj_addr);
                if (it == safe::reverse_pointer_map.end()) {
                    if (slab->test_slot(j) == 0) {
                        pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                        rps[i * object_num + j] = nullptr;
                        // common::info("Empty slot in evicting slab %p slot %d", slab, j);
                        continue;
                    }
                    common::debug("Object num per slab: %d", object_num);
                    common::debug("Slot : %d", slab->test_slot(j));
                    DEBUG_PANIC("Failed to find RemotablePointer in reverse_pointer_map");
                    pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                    rps[i * object_num + j] = nullptr;
                    continue;
                }
                auto rp_from_map = it->second;
                DEBUG_ASSERT(rp_from_map == rp_from_objmeta, "RemotablePointer is not the same");
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            #endif

            auto rp = rp_from_objmeta;
            auto addr_from_pointer = rp->load_pointer() & safe::RemotablePointer::address_mask;
            if (addr_from_pointer != (uint64_t)obj_addr) {
                common::error("RemotablePointer address is not the same, expected: %p, got: %p", obj_addr, (void*)addr_from_pointer);
                common::error("Pointer Content: %lx", rp->load_pointer());
                DEBUG_PANIC("RemotablePointer address is not the same");
            }
            rps[i * object_num + j] = rp;

            // Set E bit
            while (evicting_termination == 0) {
                auto pointer_content = rp->load_pointer();
                if (pointer_content & safe::RemotablePointer::evicting_mask || pointer_content & safe::RemotablePointer::moving_mask) {
                    DEBUG_PANIC("M/E bit should not be set");
                }

                // If A bit set
                if(pointer_content & safe::RemotablePointer::access_mask) {
                    continue;
                }

                auto new_pointer_content = pointer_content | safe::RemotablePointer::evicting_mask;
                if (!rp->cas_pointer(pointer_content, new_pointer_content)) {
                    continue;
                }
                slab_task->obj_tasks.push_back(CrossCodingObjTask{rp, new_pointer_content, remote_slab_id[i], i, j});
                break;
            }
        }
    }
    // Evict cold slabs to remote node
    for (int i = 0; i < data_slab_num; i++) {
        auto slab = slabs[i];
        auto remote_slab = remote_slabs[i];
        auto r_slab_id = remote_slab_id[i];
        auto remote_node_id = remote_slab->get_node_id();
        auto rc = net::tl_net_res->rcs[remote_node_id];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)slab->get_start_addr();
        sge.length = slab->get_num_pages() * mm::page_size_;
        sge.lkey = slab->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)remote_slab->get_start_addr();
        wr.wr.rdma.rkey = remote_slab->rkey;
        wr.wr_id = wr_id_start++;
        cross_slab_task_map[wr.wr_id] = slab_task;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }
        on_flight_reqs++;
    }
    non_ft_poll_cq();
}

void Evicting::rep3_evict(Slab **local_slabs) {
    auto slab_num = 1;
    auto remote_num = 6;
    auto rep = 3;
    auto remote_slab_num = slab_num * remote_num;
    int size_class = local_slabs[0]->get_size_class();
    debug_evict_slab_num += local_slabs[0]->get_num_pages() * slab_num;
    // Allocate remote slabs
    Slab *remote_slabs[remote_slab_num];
    uint64_t remote_slab_id[remote_slab_num];
    auto page_num = local_slabs[0]->get_num_pages();

    // Allocate remote slabs
    for (int i = 0; i < remote_slab_num; i++) {
        auto remote_slab = evicting_instance->far_cache[i % ec::ec_m]->allocate_slab(size_class, 0);
        if (remote_slab == nullptr) {
            common::error("Failed to allocate remote slab from node id: %d, ip: %s", i, net::g_net_res->remote_ips[i].c_str());
            DEBUG_PANIC("Failed to allocate remote slab");
            exit(1);
        }
        auto r_slab_id = get_new_remote_slab_id();
        add_slab_to_map(r_slab_id, remote_slab);
        remote_slabs[i] = remote_slab;
        remote_slab_id[i] = r_slab_id;
    }

    auto stp_ = new ec::SlabStripe(ec::ec_m, remote_slabs);
    for (int i = 0; i < remote_slab_num; i ++) {
        remote_slabs[i]->set_stripe((uint64_t*)stp_);
    }
    #if (BREAKDOWN_EVICTING)
        auto start_evicting_cold_slabs = std::chrono::high_resolution_clock::now();
    #endif
    // Set E bit to slabs
    auto object_num = size_map.get_object_num_per_slab(size_class);
    std::vector<safe::RemotablePointer*> rps;
    std::vector<uint64_t> e_pointer_contents; // Pointer contents with E bit set
    rps.resize(object_num * slab_num);
    e_pointer_contents.resize(object_num * slab_num);

    for (int i = 0; i < slab_num; i++) {
        auto slab = local_slabs[i];
        for (int j = 0; j < object_num; j++) {
            if (slab->test_slot(j) == 0) {
                rps[i * object_num + j] = nullptr;
                continue;
            }
            // Get RemotablePointer from reverse_pointer_map
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
            uint64_t obj_content = *(uint64_t*)obj_addr;
            auto rp_from_objmeta = reinterpret_cast<safe::RemotablePointer*>(obj_content);
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                auto it = safe::reverse_pointer_map.find(obj_addr);
                if (it == safe::reverse_pointer_map.end()) {
                    if (slab->test_slot(j) == 0) {
                        pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                        rps[i * object_num + j] = nullptr;
                        // common::info("Empty slot in evicting slab %p slot %d", slab, j);
                        continue;
                    }
                    common::debug("Object num per slab: %d", object_num);
                    common::debug("Slot : %d", slab->test_slot(j));
                    DEBUG_PANIC("Failed to find RemotablePointer in reverse_pointer_map");
                    pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                    rps[i * object_num + j] = nullptr;
                    continue;
                }
                auto rp_from_map = it->second;
                DEBUG_ASSERT(rp_from_map == rp_from_objmeta, "RemotablePointer is not the same");
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            #endif

            auto rp = rp_from_objmeta;
            auto addr_from_pointer = rp->load_pointer() & safe::RemotablePointer::address_mask;
            if (addr_from_pointer != (uint64_t)obj_addr) {
                common::error("RemotablePointer address is not the same, expected: %p, got: %p", obj_addr, (void*)addr_from_pointer);
                common::error("Pointer Content: %lx", rp->load_pointer());
                DEBUG_PANIC("RemotablePointer address is not the same");
            }
            rps[i * object_num + j] = rp;

            // Set E bit
            while (evicting_termination == 0) {
                auto pointer_content = rp->load_pointer();
                if (pointer_content & safe::RemotablePointer::evicting_mask || pointer_content & safe::RemotablePointer::moving_mask) {
                    DEBUG_PANIC("M/E bit should not be set");
                }

                // If A bit set
                if(pointer_content & safe::RemotablePointer::access_mask) {
                    continue;
                }

                auto new_pointer_content = pointer_content | safe::RemotablePointer::evicting_mask;
                if (!rp->cas_pointer(pointer_content, new_pointer_content)) {
                    continue;
                }
                e_pointer_contents[i * object_num + j] = new_pointer_content;
                break;
            }
        }
    }

    // Evict cold slabs to remote node
    for (int i = 0; i < rep; i++) {
        auto slab = local_slabs[0];
        auto remote_slab = remote_slabs[i];
        auto r_slab_id = remote_slab_id[i];
        auto remote_node_id = remote_slab->get_node_id();
        auto rc = net::tl_net_res->rcs[remote_node_id];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)slab->get_start_addr();
        sge.length = slab->get_num_pages() * mm::page_size_;
        sge.lkey = slab->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)remote_slab->get_start_addr();
        wr.wr.rdma.rkey = remote_slab->rkey;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }
    }

    // Poll send completion
    // Wait for all send requests to complete
    ibv_wc wcs[remote_slab_num];
    int poll_result;
    int complete_num = 0;
    do {
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, remote_slab_num, wcs);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
        }
        complete_num += poll_result;
    } while (complete_num < rep);

    // Update RemotablePointers to remote slab
    for (int i = 0; i < slab_num; i++) {
        auto slab = local_slabs[i];
        auto remote_slab = remote_slabs[i];
        auto r_slab_id = remote_slab_id[i];
        auto object_num = size_map.get_object_num_per_slab(size_class);
        for (int j = 0; j < object_num; j++) {
            auto rp = rps[i * object_num + j];
            if (rp == nullptr) {
                continue;
            }
            auto key = (r_slab_id << 13) | j;
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
                safe::remote_reverse_pointer_map[key] = rp;
                pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);
            #endif

            // Set reverse_pointer_map
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                safe::reverse_pointer_map.erase(obj_addr);
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            #endif

            // Set remote slab bitmap
            remote_slab->mark_slot(j);

            uint64_t r_pointer_content = 0;
            // Set the object slot to the slab id.
            r_pointer_content = safe::RemotablePointer::set_slab_id(r_pointer_content, r_slab_id);
            // Set the object slot to the object slot.
            r_pointer_content = safe::RemotablePointer::set_object_slot(r_pointer_content, j);
            auto res = rp->cas_pointer(e_pointer_contents[i * object_num + j], r_pointer_content);
            if (!res) {
                remote_slab->clear_slot(j);
                #if (DEBUG_OBJ_METADATA)
                    pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
                    safe::remote_reverse_pointer_map.erase(key);
                    pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);
                #endif
                continue;
            }
            #if (BREAKDOWN_EXP)
                rp->swap_out_object_record();
            #endif
        }
    }

    // Update remote slab status
    for (int i = 0; i < remote_slab_num; i++) {
        auto remote_slab = remote_slabs[i];
        remote_slab->set_stat(SlabStatus::REMOTE, remote_slab_id[i]);
    }

    ec::slab_stripe_lists_cc_->add_new_stripe(size_class, stp_);
}


void Evicting::non_ft_evict(Slab **local_slabs, int slab_num) {
    int size_class = local_slabs[0]->get_size_class();
    debug_evict_slab_num += local_slabs[0]->get_num_pages() * slab_num;
    // Allocate remote slabs
    Slab *remote_slabs[slab_num];
    uint64_t remote_slab_id[slab_num];
    auto page_num = local_slabs[0]->get_num_pages();

    // Allocate remote slabs
    for (int i = 0; i < slab_num; i++) {
        auto remote_slab = evicting_instance->far_cache[i % ec::ec_m]->allocate_slab(local_slabs[0]->get_size_class(), 0);
        if (remote_slab == nullptr) {
            common::error("Failed to allocate remote slab from node id: %d, ip: %s", i, net::g_net_res->remote_ips[i].c_str());
            DEBUG_PANIC("Failed to allocate remote slab");
            exit(1);
        }
        auto r_slab_id = get_new_remote_slab_id();
        add_slab_to_map(r_slab_id, remote_slab);
        remote_slabs[i] = remote_slab;
        remote_slab_id[i] = r_slab_id;
    }

    auto stp_ = new ec::SlabStripe(ec::ec_m, remote_slabs);
    for (int i = 0; i < slab_num; i ++) {
        remote_slabs[i]->set_stripe((uint64_t*)stp_);
    }
    #if (BREAKDOWN_EVICTING)
        auto start_evicting_cold_slabs = std::chrono::high_resolution_clock::now();
    #endif
    // Set E bit to slabs
    auto object_num = size_map.get_object_num_per_slab(size_class);
    std::vector<safe::RemotablePointer*> rps;
    std::vector<uint64_t> e_pointer_contents; // Pointer contents with E bit set
    rps.resize(object_num * slab_num);
    e_pointer_contents.resize(object_num * slab_num);

    for (int i = 0; i < slab_num; i++) {
        auto slab = local_slabs[i];
        for (int j = 0; j < object_num; j++) {
            if (slab->test_slot(j) == 0) {
                rps[i * object_num + j] = nullptr;
                continue;
            }
            // Get RemotablePointer from reverse_pointer_map
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
            uint64_t obj_content = *(uint64_t*)obj_addr;
            auto rp_from_objmeta = reinterpret_cast<safe::RemotablePointer*>(obj_content);
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                auto it = safe::reverse_pointer_map.find(obj_addr);
                if (it == safe::reverse_pointer_map.end()) {
                    if (slab->test_slot(j) == 0) {
                        pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                        rps[i * object_num + j] = nullptr;
                        // common::info("Empty slot in evicting slab %p slot %d", slab, j);
                        continue;
                    }
                    common::debug("Object num per slab: %d", object_num);
                    common::debug("Slot : %d", slab->test_slot(j));
                    DEBUG_PANIC("Failed to find RemotablePointer in reverse_pointer_map");
                    pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                    rps[i * object_num + j] = nullptr;
                    continue;
                }
                auto rp_from_map = it->second;
                DEBUG_ASSERT(rp_from_map == rp_from_objmeta, "RemotablePointer is not the same");
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            #endif

            auto rp = rp_from_objmeta;
            auto addr_from_pointer = rp->load_pointer() & safe::RemotablePointer::address_mask;
            if (addr_from_pointer != (uint64_t)obj_addr) {
                common::error("RemotablePointer address is not the same, expected: %p, got: %p", obj_addr, (void*)addr_from_pointer);
                common::error("Pointer Content: %lx", rp->load_pointer());
                DEBUG_PANIC("RemotablePointer address is not the same");
            }
            rps[i * object_num + j] = rp;

            // Set E bit
            while (evicting_termination == 0) {
                auto pointer_content = rp->load_pointer();
                if (pointer_content & safe::RemotablePointer::evicting_mask || pointer_content & safe::RemotablePointer::moving_mask) {
                    DEBUG_PANIC("M/E bit should not be set");
                }

                // If A bit set
                if(pointer_content & safe::RemotablePointer::access_mask) {
                    continue;
                }

                auto new_pointer_content = pointer_content | safe::RemotablePointer::evicting_mask;
                if (!rp->cas_pointer(pointer_content, new_pointer_content)) {
                    continue;
                }
                e_pointer_contents[i * object_num + j] = new_pointer_content;
                break;
            }
        }
    }

    // Evict cold slabs to remote node
    for (int i = 0; i < slab_num; i++) {
        auto slab = local_slabs[i];
        auto remote_slab = remote_slabs[i];
        auto r_slab_id = remote_slab_id[i];
        auto remote_node_id = remote_slab->get_node_id();
        auto rc = net::tl_net_res->rcs[remote_node_id];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)slab->get_start_addr();
        sge.length = slab->get_num_pages() * mm::page_size_;
        sge.lkey = slab->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)remote_slab->get_start_addr();
        wr.wr.rdma.rkey = remote_slab->rkey;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }
    }

    // Poll send completion
    // Wait for all send requests to complete
    ibv_wc wcs[slab_num];
    int poll_result;
    int complete_num = 0;
    do {
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, slab_num, wcs);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
        }
        complete_num += poll_result;
    } while (complete_num < slab_num);

    // Update RemotablePointers to remote slab
    for (int i = 0; i < slab_num; i++) {
        auto slab = local_slabs[i];
        auto remote_slab = remote_slabs[i];
        auto r_slab_id = remote_slab_id[i];
        auto object_num = size_map.get_object_num_per_slab(size_class);
        for (int j = 0; j < object_num; j++) {
            auto rp = rps[i * object_num + j];
            if (rp == nullptr) {
                continue;
            }
            auto key = (r_slab_id << 13) | j;
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
                safe::remote_reverse_pointer_map[key] = rp;
                pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);
            #endif

            // Set reverse_pointer_map
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                safe::reverse_pointer_map.erase(obj_addr);
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            #endif

            // Set remote slab bitmap
            remote_slab->mark_slot(j);

            uint64_t r_pointer_content = 0;
            // Set the object slot to the slab id.
            r_pointer_content = safe::RemotablePointer::set_slab_id(r_pointer_content, r_slab_id);
            // Set the object slot to the object slot.
            r_pointer_content = safe::RemotablePointer::set_object_slot(r_pointer_content, j);
            auto res = rp->cas_pointer(e_pointer_contents[i * object_num + j], r_pointer_content);
            if (!res) {
                remote_slab->clear_slot(j);
                #if (DEBUG_OBJ_METADATA)
                    pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
                    safe::remote_reverse_pointer_map.erase(key);
                    pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);
                #endif
                continue;
            }
            #if (BREAKDOWN_EXP)
                rp->swap_out_object_record();
            #endif
        }
    }

    // Update remote slab status
    for (int i = 0; i < slab_num; i++) {
        auto remote_slab = remote_slabs[i];
        remote_slab->set_stat(SlabStatus::REMOTE, remote_slab_id[i]);
    }

    ec::slab_stripe_lists_cc_->add_new_stripe(size_class, stp_);
}

void Evicting::non_ft_poll_cq() {
    do {
        ibv_wc wcs[128];
        memset(wcs, 0, sizeof(wcs));
        int poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 128, wcs);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            int if_free_task = 0;
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
            DEBUG_ASSERT(wcs[i].opcode == IBV_WC_RDMA_WRITE, "Not write req");
            auto wr_id = wcs[i].wr_id;
            auto it = cross_slab_task_map.find(wr_id);
            if (it == cross_slab_task_map.end()) {
                common::error("Failed to find task for wr_id: %lu", wr_id);
                DEBUG_PANIC("Failed to find task for wr_id");
            }
            auto task = it->second;
            // common::info("Completed task for wr_id: %lu, slab_task_id: %lu, idx: %d, %p", wr_id, task->slab_task_id, task->idx, task);
            task->remain_reqs_num --;
            if (task->remain_reqs_num == 0) {
                // Update RemotablePointers to remote slab
                for (auto obj_task : task->obj_tasks) {
                    auto rp = obj_task.rp;
                    DEBUG_ASSERT(rp, "RP should not be null");
                    // Set remote slab bitmap
                    task->remote_slabs[obj_task.node_id]->mark_slot(obj_task.idx);

                    uint64_t r_pointer_content = 0;
                    // Set the object slot to the slab id.
                    r_pointer_content = safe::RemotablePointer::set_slab_id(r_pointer_content, obj_task.slab_id);
                    // Set the object slot to the object slot.
                    r_pointer_content = safe::RemotablePointer::set_object_slot(r_pointer_content, obj_task.idx);
                    auto res = rp->cas_pointer(obj_task.rp_e_content, r_pointer_content);
                    if (!res) {
                        task->remote_slabs[obj_task.node_id]->clear_slot(obj_task.idx);
                        continue;
                    }
                }

                // Update remote slab status
                for (int i = 0; i < ec::ec_k; i++) {
                    auto remote_slab = task->remote_slabs[i];
                    remote_slab->set_stat(SlabStatus::REMOTE, task->remote_slab_id[i]);
                }

                // Update stripe status
                auto stripe = task->stripe;
                ec::slab_stripe_lists_cc_->add_new_stripe(task->size_class, stripe);
                DEBUG_ASSERT(stripe->get_slab(0) == task->remote_slabs[0], "");
                DEBUG_ASSERT(stripe->get_slab(0)->get_size_class() == task->size_class, "");

                // Free local slab
                for (int i = 0; i < ec::ec_k; i ++) {
                    debug_evict_release_slab_num += task->local_slabs[i]->get_num_pages();
                    l_pageheap->release_slab(task->local_slabs[i]);
                }
                // Remove the task from wrid_task_map
                cross_slab_task_map.erase(it);
                // Free the task later
                if_free_task = 1;
            }
            on_flight_reqs--;
            if (if_free_task) {
                delete task;
            }
        }

    } while (on_flight_reqs > max_on_flight_reqs);
}


void Evicting::cross_coding_poll_cq() {
    do {
        ibv_wc wcs[32];
        memset(wcs, 0, sizeof(wcs));
        int poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 32, wcs);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            int if_free_task = 0;
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
            DEBUG_ASSERT(wcs[i].opcode == IBV_WC_RDMA_WRITE, "Not write req");
            auto wr_id = wcs[i].wr_id;
            auto it = cross_slab_task_map.find(wr_id);
            if (it == cross_slab_task_map.end()) {
                common::error("Failed to find task for wr_id: %lu", wr_id);
                DEBUG_PANIC("Failed to find task for wr_id");
            }
            auto task = it->second;
            // common::info("Completed task for wr_id: %lu, slab_task_id: %lu, idx: %d, %p", wr_id, task->slab_task_id, task->idx, task);
            task->remain_reqs_num --;
            if (task->remain_reqs_num == 0) {
                // Update RemotablePointers to remote slab
                for (auto obj_task : task->obj_tasks) {
                    auto rp = obj_task.rp;
                    DEBUG_ASSERT(rp, "RP should not be null");
                    // Set remote slab bitmap
                    task->remote_slabs[obj_task.node_id]->mark_slot(obj_task.idx);

                    uint64_t r_pointer_content = 0;
                    // Set the object slot to the slab id.
                    r_pointer_content = safe::RemotablePointer::set_slab_id(r_pointer_content, obj_task.slab_id);
                    // Set the object slot to the object slot.
                    r_pointer_content = safe::RemotablePointer::set_object_slot(r_pointer_content, obj_task.idx);
                    auto res = rp->cas_pointer(obj_task.rp_e_content, r_pointer_content);
                    if (!res) {
                        task->remote_slabs[obj_task.node_id]->clear_slot(obj_task.idx);
                        continue;
                    }
                }

                // Mark all Parity slabs slots
                for (int i = ec::ec_k; i < ec::ec_m; i++) {
                    auto remote_slab = task->remote_slabs[i];
                    auto object_num = size_map.get_object_num_per_slab(task->size_class);
                    for (int j = 0; j < object_num; j++) {
                        remote_slab->mark_slot(j);
                    }
                }

                // Update remote slab status
                for (int i = 0; i < ec::ec_k; i++) {
                    auto remote_slab = task->remote_slabs[i];
                    remote_slab->set_stat(SlabStatus::REMOTE, task->remote_slab_id[i]);
                }

                for (int i = ec::ec_k; i < ec::ec_m; i++) {
                    auto remote_slab = task->remote_slabs[i];
                    remote_slab->set_stat(SlabStatus::PARITY);
                }
                // Update stripe status
                auto stripe = task->stripe;
                ec::slab_stripe_lists_cc_->add_new_stripe(task->size_class, stripe);

                // Free local slab
                for (int i = 0; i < ec::ec_k; i ++) {
                    debug_evict_release_slab_num += task->local_slabs[i]->get_num_pages();
                    l_pageheap->release_slab(task->local_slabs[i]);
                }
                // Remove the task from wrid_task_map
                cross_slab_task_map.erase(it);
                // Free the task later
                if_free_task = 1;
            }
            on_flight_reqs--;
            if (if_free_task) {
                delete task;
            }
        }

    } while (on_flight_reqs > max_on_flight_reqs);
}


void Evicting::cross_coding_async(Slab **local_slabs, int slab_num) {
    if (slab_num != ec::ec_k) {
        common::error("Slab num should be equal to k");
        DEBUG_PANIC("Slab num should be equal to k");
        exit(1);
    }
    int size_class = local_slabs[0]->get_size_class();
    debug_evict_slab_num += local_slabs[0]->get_num_pages() * slab_num;
    // Allocate remote slabs
    Slab *remote_slabs[ec::ec_m];
    uint64_t remote_slab_id[ec::ec_m];
    auto page_num = local_slabs[0]->get_num_pages();
    Slab *slabs[ec::ec_m];

    for (int i = 0; i < ec::ec_k; i++) {
        slabs[i] = local_slabs[i];
    }
    for (int i = 0; i < ec::ec_p; i++) {
        slabs[i + ec::ec_k] = evicting_instance->parity_slabs[i];
    }
    CrossCodingSlabTask *slab_task = new CrossCodingSlabTask();
    slab_task->size_class = size_class;

    // Allocate remote slabs
    for (int i = 0; i < ec::ec_m; i++) {
        auto remote_slab = evicting_instance->far_cache[i]->allocate_slab(local_slabs[0]->get_size_class(), 1);
        if (remote_slab == nullptr) {
            common::error("Failed to allocate remote slab from node id: %d, ip: %s", i, net::g_net_res->remote_ips[i].c_str());
            DEBUG_PANIC("Failed to allocate remote slab");
            exit(1);
        }
        auto r_slab_id = get_new_remote_slab_id();
        add_slab_to_map(r_slab_id, remote_slab);
        remote_slabs[i] = remote_slab;
        remote_slab_id[i] = r_slab_id;
        slab_task->remote_slabs[i] = remote_slab;
        slab_task->remote_slab_id[i] = r_slab_id;
    }

    auto stp_ = new ec::SlabStripe(ec::ec_m, remote_slabs);
    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i]->set_stripe((uint64_t *)stp_);
    }

    // Set E bit to slabs
    auto data_slab_num = ec::ec_k;
    auto object_num = size_map.get_object_num_per_slab(size_class);
    std::vector<safe::RemotablePointer*> rps;
    rps.resize(object_num * data_slab_num);

    slab_task->stripe_id = stp_->get_stripe_id();
    slab_task->stripe = stp_;
    slab_task->remain_reqs_num = ec::ec_m;
    for (int i = 0; i < data_slab_num; i++) {
        slab_task->local_slabs[i] = local_slabs[i];
        auto slab = slabs[i];
        for (int j = 0; j < object_num; j++) {
            if (slab->test_slot(j) == 0) {
                rps[i * object_num + j] = nullptr;
                continue;
            }
            // Get RemotablePointer from reverse_pointer_map
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
            uint64_t obj_content = *(uint64_t*)obj_addr;
            auto rp_from_objmeta = reinterpret_cast<safe::RemotablePointer*>(obj_content);
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                auto it = safe::reverse_pointer_map.find(obj_addr);
                if (it == safe::reverse_pointer_map.end()) {
                    if (slab->test_slot(j) == 0) {
                        pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                        rps[i * object_num + j] = nullptr;
                        // common::info("Empty slot in evicting slab %p slot %d", slab, j);
                        continue;
                    }
                    common::debug("Object num per slab: %d", object_num);
                    common::debug("Slot : %d", slab->test_slot(j));
                    DEBUG_PANIC("Failed to find RemotablePointer in reverse_pointer_map");
                    pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                    rps[i * object_num + j] = nullptr;
                    continue;
                }
                auto rp_from_map = it->second;
                DEBUG_ASSERT(rp_from_map == rp_from_objmeta, "RemotablePointer is not the same");
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            #endif

            auto rp = rp_from_objmeta;
            auto addr_from_pointer = rp->load_pointer() & safe::RemotablePointer::address_mask;
            if (addr_from_pointer != (uint64_t)obj_addr) {
                common::error("RemotablePointer address is not the same, expected: %p, got: %p", obj_addr, (void*)addr_from_pointer);
                common::error("Pointer Content: %lx", rp->load_pointer());
                DEBUG_PANIC("RemotablePointer address is not the same");
            }
            rps[i * object_num + j] = rp;

            // Set E bit
            while (evicting_termination == 0) {
                auto pointer_content = rp->load_pointer();
                if (pointer_content & safe::RemotablePointer::evicting_mask || pointer_content & safe::RemotablePointer::moving_mask) {
                    DEBUG_PANIC("M/E bit should not be set");
                }

                // If A bit set
                if(pointer_content & safe::RemotablePointer::access_mask) {
                    continue;
                }

                auto new_pointer_content = pointer_content | safe::RemotablePointer::evicting_mask;
                if (!rp->cas_pointer(pointer_content, new_pointer_content)) {
                    continue;
                }
                slab_task->obj_tasks.push_back(CrossCodingObjTask{rp, new_pointer_content, remote_slab_id[i], i, j});
                break;
            }
        }
    }
    // Evict cold slabs to remote node
    for (int i = 0; i < data_slab_num; i++) {
        auto slab = slabs[i];
        auto remote_slab = remote_slabs[i];
        auto r_slab_id = remote_slab_id[i];
        auto remote_node_id = remote_slab->get_node_id();
        auto rc = net::tl_net_res->rcs[remote_node_id];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)slab->get_start_addr();
        sge.length = slab->get_num_pages() * mm::page_size_;
        sge.lkey = slab->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)remote_slab->get_start_addr();
        wr.wr.rdma.rkey = remote_slab->rkey;
        wr.wr_id = wr_id_start++;
        cross_slab_task_map[wr.wr_id] = slab_task;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }
        on_flight_reqs++;
    }

    // Do Erasure Coding
    uint8_t *data[ec::ec_k];
    uint8_t *parity[ec::ec_p];
    int len = slabs[0]->get_num_pages() * mm::page_size_;
    for (int i = 0; i < ec::ec_k; i++) {
        data[i] = reinterpret_cast<uint8_t*>(slabs[i]->get_start_addr());
    }
    for (int i = ec::ec_k; i < ec::ec_m; i++) {
        parity[i - ec::ec_k] = reinterpret_cast<uint8_t*>(slabs[i]->get_start_addr());
    }

    ec_encode_data(len, ec::ec_k, ec::ec_p, ec::g_tbls,data, parity);


    // Send p parity
    auto parity_num = ec::ec_p;
    for (int i = 0; i < parity_num; i++) {
        auto slab = slabs[i + ec::ec_k];
        auto remote_slab = remote_slabs[i + ec::ec_k];
        auto r_slab_id = remote_slab_id[i + ec::ec_k];
        auto remote_node_id = remote_slab->get_node_id();
        auto rc = net::tl_net_res->rcs[remote_node_id];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)slab->get_start_addr();
        sge.length = slabs[0]->get_num_pages() * mm::page_size_;
        sge.lkey = slab->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)remote_slab->get_start_addr();
        wr.wr.rdma.rkey = remote_slab->rkey;
        wr.wr_id = wr_id_start++;
        cross_slab_task_map[wr.wr_id] = slab_task;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }
        on_flight_reqs++;
    }

    cross_coding_poll_cq();
}

void Evicting::cross_coding(Slab **local_slabs, int slab_num) {
    if (slab_num != ec::ec_k) {
        common::error("Slab num should be equal to k");
        DEBUG_PANIC("Slab num should be equal to k");
        exit(1);
    }
    int size_class = local_slabs[0]->get_size_class();
    debug_evict_slab_num += local_slabs[0]->get_num_pages() * slab_num;
    #if (BREAKDOWN_EVICTING)
        auto start_alloc_remote_slab= std::chrono::high_resolution_clock::now();
    #endif
    // Allocate remote slabs
    Slab *remote_slabs[ec::ec_m];
    uint64_t remote_slab_id[ec::ec_m];
    auto page_num = local_slabs[0]->get_num_pages();
    Slab *slabs[ec::ec_m];

    for (int i = 0; i < ec::ec_k; i++) {
        slabs[i] = local_slabs[i];
    }
    for (int i = 0; i < ec::ec_p; i++) {
        slabs[i + ec::ec_k] = evicting_instance->parity_slabs[i];
    }

    // Allocate remote slabs
    for (int i = 0; i < ec::ec_m; i++) {
        auto remote_slab = evicting_instance->far_cache[i]->allocate_slab(local_slabs[0]->get_size_class(), 0);
        if (remote_slab == nullptr) {
            common::error("Failed to allocate remote slab from node id: %d, ip: %s", i, net::g_net_res->remote_ips[i].c_str());
            DEBUG_PANIC("Failed to allocate remote slab");
            exit(1);
        }
        auto r_slab_id = get_new_remote_slab_id();
        add_slab_to_map(r_slab_id, remote_slab);
        remote_slabs[i] = remote_slab;
        remote_slab_id[i] = r_slab_id;
    }
    #if (BREAKDOWN_EVICTING)
        auto end_alloc_remote_slab= std::chrono::high_resolution_clock::now();
        auto alloc_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_alloc_remote_slab - start_alloc_remote_slab);
        cur_breakdown.allocate_remote_slab += alloc_duration.count();
    #endif

    auto stp_ = new ec::SlabStripe(ec::ec_m, remote_slabs);
    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i]->set_stripe((uint64_t *)stp_);
    }
    evict_cold_slabs_set(slabs, remote_slabs, remote_slab_id);

    // Update remote slab status
    for (int i = 0; i < ec::ec_k; i++) {
        auto remote_slab = remote_slabs[i];
        remote_slab->set_stat(SlabStatus::REMOTE, remote_slab_id[i]);
        // mm::remote_slabs_manager->insert_slab(remote_slab);
    }

    for (int i = ec::ec_k; i < ec::ec_m; i++) {
        auto remote_slab = remote_slabs[i];
        remote_slab->set_stat(SlabStatus::PARITY);
        // Parity slabs are not inserted to remote slab lists
    }
    ec::slab_stripe_lists_cc_->add_new_stripe(size_class, stp_);
}



void Evicting::self_coding_poll_cq() {
    do {
        ibv_wc wcs[128];
        memset(wcs, 0, sizeof(wcs));
        int poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 128, wcs);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            debug_poll_num ++;
            int if_free_task = 0;
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
            DEBUG_ASSERT(wcs[i].opcode == IBV_WC_RDMA_WRITE, "Not write req");
            auto wr_id = wcs[i].wr_id;
            auto it = wrid_task_map.find(wr_id);
            if (it == wrid_task_map.end()) {
                common::error("Failed to find task for wr_id: %lu", wr_id);
                DEBUG_PANIC("Failed to find task for wr_id");
            }
            auto task = it->second;
            // common::info("Completed task for wr_id: %lu, slab_task_id: %lu, idx: %d, %p", wr_id, task->slab_task_id, task->idx, task);
            task->return_reqs_num++;
            if (task->return_reqs_num == ec::ec_m) {
                // All requests for this object are completed
                for (int i = 0; i < ec::ec_m; i++) {
                    auto remote_slab = task->remote_slabs[i];
                    auto slot_idx = task->idx;
                    remote_slab->mark_slot(slot_idx);
                }

                // Set rp R bit
                auto rp = task->rp;
                uint64_t new_pointer_content = 0;
                new_pointer_content = safe::RemotablePointer::set_stripe_id(new_pointer_content, task->stripe_id);
                new_pointer_content = safe::RemotablePointer::set_object_slot(new_pointer_content, task->idx);
                auto res = rp->cas_pointer(task->rp_e_content, new_pointer_content);
                if (!res) {
                    // If CAS failed, set slab->clear_slot(slot_idx)
                    for (int i = 0; i < ec::ec_m; i++) {
                        auto remote_slab = task->remote_slabs[i];
                        auto slot_idx = task->idx;
                        remote_slab->clear_slot(slot_idx);
                    }
                }
                // Remove the task from wrid_task_map
                wrid_task_map.erase(it);
                // Free the task later
                if_free_task = 1;
            }
            auto stripe_id = task->stripe_id;
            auto it2 = stripe_id_to_remain_reqs_num_map.find(stripe_id);
            if (it2 == stripe_id_to_remain_reqs_num_map.end()) {
                common::error("Failed to find stripe id: %lu", stripe_id);
                DEBUG_PANIC("Failed to find stripe id");
            }
            auto &stripe_packer= it2->second;
            stripe_packer.remain_reqs_num--;
            if (stripe_packer.remain_reqs_num == 0) {
                // All requests for this stripe are completed
                // Set all slabs in this stripe to REMOTE
                for (int i = 0; i < ec::ec_k; i++) {
                    auto remote_slab = task->remote_slabs[i];
                    // common::info("Stripe ID: %lu, Slab ID %lu, Slab Stat %d", stripe_id, task->remote_slab_id[i], remote_slab->get_stat());
                    remote_slab->set_stat(SlabStatus::REMOTE, task->remote_slab_id[i]);
                }

                for (int i = ec::ec_k; i < ec::ec_m; i++) {
                    auto remote_slab = task->remote_slabs[i];
                    remote_slab->set_stat(SlabStatus::PARITY);
                }
                auto cur_stripe = stripe_packer.stripe;
                auto cur_obj_size_class = stripe_packer.size_class;
                int split_size_class = size_map.get_size_class(size_map.class_to_size(cur_obj_size_class) / ec::ec_k);
                DEBUG_ASSERT(split_size_class == task->remote_slabs[0]->get_size_class(), "Split size class should be equal to remote slab size class");
                ec::slab_stripe_lists_sc_->add_new_stripe(split_size_class, cur_stripe);
                stripe_id_to_remain_reqs_num_map.erase(it2);
                debug_done_stripe ++;
            }
            auto slab_task_it = slab_task_map.find(task->slab_task_id);
            if (slab_task_it == slab_task_map.end()) {
                common::error("Failed to find slab task for slab_task_id: %lu", task->slab_task_id);
                DEBUG_PANIC("Failed to find slab task for slab_task_id");
            }
            auto &slab_task = slab_task_it->second;
            // common::info("Completed slab task id: %lu, remain reqs num: %d", slab_task.slab_task_id, slab_task.remain_reqs_num);
            slab_task.remain_reqs_num--;
            if (slab_task.remain_reqs_num == 0) {
                // All requests for this slab are completed
                // Return the slab to pageheap
                debug_evict_release_slab_num += slab_task.local_slab->get_num_pages();
                l_pageheap->release_slab(slab_task.local_slab);
                // common::info("Erased slab task id: %lu", slab_task.slab_task_id);
                slab_task_map.erase(slab_task_it);
            }
            on_flight_reqs--;
            if (if_free_task) {
                delete task;
            }
        }
        // if (poll_result !=0 && current_size_class == 1) {
        //     common::info("on f %d", on_flight_reqs);
        // }
    } while (on_flight_reqs > max_on_flight_reqs);
}

void Evicting::self_coding_multi_slabs_async(std::vector<Slab *> &slabs) {
    // common::info("Self coding multi slabs async, slabs num: %lu", slabs.size());
    // common::info("%d %d", debug_on_going_stripe, debug_done_stripe);
    if (slabs.size() <= 0) {
        common::error("Slabs size should be greater than 0");
        DEBUG_PANIC("Slabs size should be greater than 0");
        return;
    }

    auto size_class = slabs[0]->get_size_class();
    auto split_size = size_map.class_to_size(size_class) / ec::ec_k;
    auto split_size_class = size_map.get_size_class(split_size);
    auto split_num_per_slab = size_map.get_object_num_per_slab(split_size_class);
    auto object_num_per_slab = size_map.get_object_num_per_slab(size_class);
    auto object_num_total = slabs.size() * object_num_per_slab;
    // DEBUG_ASSERT(object_num_total == split_num_per_slab, "Object num total should be equal to split num per slab");
    Slab *remote_slabs[ec::ec_m];
    uint64_t remote_slab_id[ec::ec_m];
    int aync_ = 0;
    if (size_class >= aync_boder) {
        aync_ = 1;
    }
    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i] = evicting_instance->far_cache[i]->allocate_slab(split_size_class, aync_);
        if (remote_slabs[i] == nullptr) {
            common::error("Failed to allocate remote slab from node id: %d, ip: %s", i, net::g_net_res->remote_ips[i].c_str());
            DEBUG_PANIC("Failed to allocate remote slab");
            exit(1);
        }
        remote_slab_id[i] = get_new_remote_slab_id();
        add_slab_to_map(remote_slab_id[i], remote_slabs[i]);
        debug_evict_alloc_num += mm::size_map.class_to_pages(split_size_class);
    }
    // Calculate slabs amout and remote slabs amount
    // auto slabs_amount = slabs.size() * size_map.class_to_pages(size_class) * page_size_;
    // auto remote_slabs_amount = ec::ec_m * size_map.class_to_pages(split_size_class) * page_size_;
    // common::info("Self coding multi slabs async, slabs num: %lu, slabs amount: %lu, remote slabs amount: %lu",
    //     slabs.size(), slabs_amount, remote_slabs_amount);

    // Allocate a new stripe
    auto new_stripe = new ec::SlabStripe(ec::ec_m, remote_slabs);
    ec::slab_stripe_add(new_stripe->get_stripe_id(), new_stripe);
    stripe_id_to_remain_reqs_num_map[new_stripe->get_stripe_id()] = {new_stripe, (int)size_class, (int)object_num_total * ec::ec_m};
    debug_on_going_stripe ++;

    int start_idx = 0;
    for (auto slab : slabs) {
        if (slab->get_size_class() != size_class) {
            common::error("Slab size class should be the same");
            DEBUG_PANIC("Slab size class should be the same");
            return;
        }
        if (size_class >= aync_boder) {
            debug_evict_slab_num += slab->get_num_pages();
            self_coding_async(slab, remote_slabs, remote_slab_id,
                start_idx, new_stripe->get_stripe_id(), new_stripe);
            start_idx += object_num_per_slab;
            self_coding_poll_cq();
        } else {
            // Not used
            // DEBUG_PANIC("");
            debug_evict_slab_num += slab->get_num_pages();
            self_coding_sync_2(slab, remote_slabs, remote_slab_id,
                start_idx, new_stripe->get_stripe_id(), new_stripe);
            start_idx += object_num_per_slab;
            debug_evict_release_slab_num += slab->get_num_pages();
            l_pageheap->release_slab(slab);
        }
    }
    if (size_class < aync_boder) {
        for (int i = 0; i < ec::ec_k; i++) {
            auto remote_slab = remote_slabs[i];
            remote_slab->set_stat(SlabStatus::REMOTE, remote_slab_id[i]);
        }

        for (int i = ec::ec_k; i < ec::ec_m; i++) {
            auto remote_slab = remote_slabs[i];
            remote_slab->set_stat(SlabStatus::PARITY);
        }
        auto cur_stripe = new_stripe;
        auto cur_obj_size_class = size_class;
        int split_size_class = size_map.get_size_class(size_map.class_to_size(cur_obj_size_class) / ec::ec_k);
        DEBUG_ASSERT(split_size_class ==remote_slabs[0]->get_size_class(), "Split size class should be equal to remote slab size class");
        ec::slab_stripe_lists_sc_->add_new_stripe(split_size_class, cur_stripe);
    } else {
        self_coding_poll_cq();
    }
}


// Self-coding one slab
void Evicting::self_coding_async(Slab *slab, Slab **remote_slabs, uint64_t *remote_slab_id,
    int stripe_start_slot_idx, ec::stripe_id_t stripe_id, ec::SlabStripe *stripe) {
    // For every objects on Slab, we split the object into k pieces
    // and store the k pieces in k different remote objects
    auto object_num = size_map.get_object_num_per_slab(slab->get_size_class());
    auto object_size_class = slab->get_size_class();
    auto object_size = size_map.class_to_size(object_size_class);
    auto remote_split_size = object_size / ec::ec_k;
    auto remote_split_size_class = size_map.get_size_class(remote_split_size);
    auto slab_start_addr = (uint64_t)slab->get_start_addr();
    auto cur_size_class = slab->get_size_class();
    void *local_parity_buffer[ec::ec_p];
    uint32_t parity_lkeys[ec::ec_p];
    for (int i = 0; i < ec::ec_p; i++) {
        local_parity_buffer[i] = evicting_instance->parity_slabs[i]->get_start_addr();
        parity_lkeys[i] = evicting_instance->parity_slabs[i]->lkey;
    }

    SelfCodingSlabTask slab_task;
    int slab_task_id = slab_task_id_start++;
    slab_task.slab_task_id = slab_task_id;
    slab_task.local_slab = slab;

    for (int slot_idx = 0; slot_idx < object_num; slot_idx++) {
        if (slab->test_slot(slot_idx) == 0) {
            // This slot is not used, skip it
            stripe_id_to_remain_reqs_num_map[stripe_id].remain_reqs_num -= ec::ec_m;
            // common::info("Skip slot idx: %d, remain reqs num for stripe id: %lu is %d", slot_idx, stripe_id, stripe_id_to_remain_reqs_num_map[stripe_id].remain_reqs_num);
            continue;
        }

        RemoteObjectSlot remote_slots[ec::ec_m];
        memset(remote_slots, 0, sizeof(RemoteObjectSlot) * ec::ec_m);
        for (int i = 0; i < ec::ec_m; i++) {
            auto remote_slab_start_addr = (uint64_t)remote_slabs[i]->get_start_addr();
            DEBUG_ASSERT(stripe_start_slot_idx + slot_idx < size_map.get_object_num_per_slab(remote_slabs[i]->get_size_class()),
                "Slot idx out of range");
            auto r_offset = (stripe_start_slot_idx + slot_idx) * size_map.class_to_size(remote_split_size_class);
            remote_slots[i].ptr = remote_slab_start_addr + r_offset;
            remote_slots[i].slab = remote_slabs[i];
            remote_slots[i].slot_idx = stripe_start_slot_idx + slot_idx;
            remote_slots[i].slab_id = remote_slab_id[i];
        }


        // Get the object pointer
        auto object_ptr = slab_start_addr + slot_idx * object_size;
        uint64_t object_content = *(uint64_t *)object_ptr;
        safe::RemotablePointer *rp = (safe::RemotablePointer *)object_content;
        auto pointer_content = rp->load_pointer();
        auto addr_from_rp = pointer_content & safe::RemotablePointer::address_mask;

        SelfCodingObjTask *obj_task = new SelfCodingObjTask();
        obj_task->rp = rp;

        // Set Object Pointer E bit
        auto retry = 0;
        uint64_t new_pointer_content = 0;
        while (evicting_termination == 0) {
            if (retry) {
                pointer_content = rp->load_pointer();
            }
            if (pointer_content & safe::RemotablePointer::evicting_mask || pointer_content & safe::RemotablePointer::moving_mask) {
                DEBUG_PANIC("M/E bit should not be set");
            }

            // If A bit set
            if(pointer_content & safe::RemotablePointer::access_mask) {
                retry = 1;
                continue;
            }

            new_pointer_content = pointer_content | safe::RemotablePointer::evicting_mask;
            if (!rp->cas_pointer(pointer_content, new_pointer_content)) {
                retry = 1;
                continue;
            }
            break;
        }
        obj_task->rp_e_content = new_pointer_content;
        obj_task->stripe_id = stripe_id;
        obj_task->slab_task_id = slab_task_id;
        obj_task->idx = remote_slots[0].slot_idx; // Should be remote slot idx
        obj_task->return_reqs_num = 0;
        for (int i = 0; i < ec::ec_m; i++) {
            obj_task->remote_slabs[i] = remote_slots[i].slab;
            obj_task->remote_slab_id[i] = remote_slots[i].slab_id;
        }

        // Send data splits
        for (int i = 0; i < ec::ec_k; i++) {
            auto l_split_addr= slab_start_addr + slot_idx * object_size + i * remote_split_size;
            auto r_split_addr = remote_slots[i].ptr;
            auto rkey = remote_slots[i].slab->rkey;
            auto node_id = remote_slabs[i]->get_node_id();
            auto rc = net::tl_net_res->rcs[node_id];

            ibv_qp *qp = rc->get_qp();
            ibv_sge sge;
            memset(&sge, 0, sizeof(sge));
            sge.addr = (uintptr_t)l_split_addr;
            sge.length = remote_split_size;
            sge.lkey = slab->lkey;

            ibv_send_wr wr;
            memset(&wr, 0, sizeof(wr));
            auto new_wr_id = wr_id_start++;
            wr.wr_id = new_wr_id;
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = r_split_addr;
            wr.wr.rdma.rkey = rkey;
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                DEBUG_PANIC("Failed to post send request");
            }
            // new_stripe->debug_set_rma_write_remote_object_addr(r_split_addr, i);
            debug_evict_used += remote_split_size;
            on_flight_reqs++;
            slab_task.remain_reqs_num++;
            debug_req_num ++;
            // common::info("Posted send request for slab task id: %lu, wr_id: %lu, idx: %d, split: %d, %p", slab_task.slab_task_id, wr.wr_id, slot_idx, i, obj_task);
            wrid_task_map.insert({wr_id_start - 1, obj_task});
        }

        // Do EC
        uint8_t *data[ec::ec_k];
        uint8_t *parity[ec::ec_p];
        int len = remote_split_size;
        for (int i = 0; i < ec::ec_k; i++) {
            auto l_split_addr= slab_start_addr + slot_idx * object_size + i * remote_split_size;
            data[i] = reinterpret_cast<uint8_t*>(l_split_addr);
        }
        for (int i = 0; i < ec::ec_p; i++) {
            parity[i] = reinterpret_cast<uint8_t*>(local_parity_buffer[i]);
        }
        ec_encode_data(len, ec::ec_k, ec::ec_p, ec::g_tbls,data, parity);

        // Send Parity
        for (int i = 0; i < ec::ec_p; i++) {
            auto l_split_addr= local_parity_buffer[i];
            auto r_split_addr = remote_slots[i + ec::ec_k].ptr;
            auto rkey = remote_slots[i + ec::ec_k].slab->rkey;
            auto node_id = remote_slabs[i + ec::ec_k]->get_node_id();
            auto rc = net::tl_net_res->rcs[node_id];

            ibv_qp *qp = rc->get_qp();
            ibv_sge sge;
            memset(&sge, 0, sizeof(sge));
            sge.addr = (uintptr_t)l_split_addr;
            sge.length = remote_split_size;
            sge.lkey = parity_lkeys[i];

            ibv_send_wr wr;
            memset(&wr, 0, sizeof(wr));
            auto new_wr_id = wr_id_start++;
            wr.wr_id = new_wr_id;
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = r_split_addr;
            wr.wr.rdma.rkey = rkey;
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                DEBUG_PANIC("Failed to post send request");
            }
            debug_evict_used += remote_split_size;
            on_flight_reqs++;
            slab_task.remain_reqs_num++;
            debug_req_num ++;
            // common::info("Posted send request for slab task id: %lu, wr_id: %lu, idx: %d, parity: %d, %p", slab_task.slab_task_id, wr.wr_id, slot_idx, i, obj_task);
            wrid_task_map.insert({wr_id_start - 1, obj_task});
        }
    }
    DEBUG_ASSERT(on_flight_reqs < 1600, "CQE not enough");

    // common::info("Self coding async, slab task id: %lu, remain reqs num: %d", slab_task.slab_task_id, slab_task.remain_reqs_num);
    slab_task_map.insert({slab_task.slab_task_id, slab_task});
}

// Self-coding one slab
void Evicting::self_coding_sync_2(Slab *slab, Slab **remote_slabs, uint64_t *remote_slab_id,
    int stripe_start_slot_idx, ec::stripe_id_t stripe_id, ec::SlabStripe *stripe) {
    // For every objects on Slab, we split the object into k pieces
    // and store the k pieces in k different remote objects
    auto object_num = size_map.get_object_num_per_slab(slab->get_size_class());
    auto object_size_class = slab->get_size_class();
    auto object_size = size_map.class_to_size(object_size_class);
    auto remote_split_size = object_size / ec::ec_k;
    auto remote_split_size_class = size_map.get_size_class(remote_split_size);
    auto slab_start_addr = (uint64_t)slab->get_start_addr();
    auto cur_size_class = slab->get_size_class();
    void *local_parity_buffer[ec::ec_p];
    uint32_t parity_lkeys[ec::ec_p];
    for (int i = 0; i < ec::ec_p; i++) {
        local_parity_buffer[i] = evicting_instance->parity_slabs[i]->get_start_addr();
        parity_lkeys[i] = evicting_instance->parity_slabs[i]->lkey;
    }

    for (int slot_idx = 0; slot_idx < object_num; slot_idx++) {
        if (slab->test_slot(slot_idx) == 0) {
            // This slot is not used, skip it
            stripe_id_to_remain_reqs_num_map[stripe_id].remain_reqs_num -= ec::ec_m;
            // common::info("Skip slot idx: %d, remain reqs num for stripe id: %lu is %d", slot_idx, stripe_id, stripe_id_to_remain_reqs_num_map[stripe_id].remain_reqs_num);
            continue;
        }

        RemoteObjectSlot remote_slots[ec::ec_m];
        memset(remote_slots, 0, sizeof(RemoteObjectSlot) * ec::ec_m);
        for (int i = 0; i < ec::ec_m; i++) {
            auto remote_slab_start_addr = (uint64_t)remote_slabs[i]->get_start_addr();
            DEBUG_ASSERT(stripe_start_slot_idx + slot_idx < size_map.get_object_num_per_slab(remote_slabs[i]->get_size_class()),
                "Slot idx out of range");
            auto r_offset = (stripe_start_slot_idx + slot_idx) * size_map.class_to_size(remote_split_size_class);
            remote_slots[i].ptr = remote_slab_start_addr + r_offset;
            remote_slots[i].slab = remote_slabs[i];
            remote_slots[i].slot_idx = stripe_start_slot_idx + slot_idx;
            remote_slots[i].slab_id = remote_slab_id[i];
        }


        // Get the object pointer
        auto object_ptr = slab_start_addr + slot_idx * object_size;
        uint64_t object_content = *(uint64_t *)object_ptr;
        safe::RemotablePointer *rp = (safe::RemotablePointer *)object_content;
        auto pointer_content = rp->load_pointer();
        auto addr_from_rp = pointer_content & safe::RemotablePointer::address_mask;

        SelfCodingObjTask *obj_task = new SelfCodingObjTask();
        obj_task->rp = rp;

        // Set Object Pointer E bit
        auto retry = 0;
        uint64_t new_pointer_content = 0;
        while (evicting_termination == 0) {
            if (retry) {
                pointer_content = rp->load_pointer();
            }
            if (pointer_content & safe::RemotablePointer::evicting_mask || pointer_content & safe::RemotablePointer::moving_mask) {
                DEBUG_PANIC("M/E bit should not be set");
            }

            // If A bit set
            if(pointer_content & safe::RemotablePointer::access_mask) {
                retry = 1;
                continue;
            }

            new_pointer_content = pointer_content | safe::RemotablePointer::evicting_mask;
            if (!rp->cas_pointer(pointer_content, new_pointer_content)) {
                retry = 1;
                continue;
            }
            break;
        }
        obj_task->rp_e_content = new_pointer_content;
        obj_task->stripe_id = stripe_id;
        obj_task->idx = remote_slots[0].slot_idx; // Should be remote slot idx
        obj_task->return_reqs_num = 0;
        for (int i = 0; i < ec::ec_m; i++) {
            obj_task->remote_slabs[i] = remote_slots[i].slab;
            obj_task->remote_slab_id[i] = remote_slots[i].slab_id;
        }

        // Send data splits
        for (int i = 0; i < ec::ec_k; i++) {
            auto l_split_addr= slab_start_addr + slot_idx * object_size + i * remote_split_size;
            auto r_split_addr = remote_slots[i].ptr;
            auto rkey = remote_slots[i].slab->rkey;
            auto node_id = remote_slabs[i]->get_node_id();
            auto rc = net::tl_net_res->rcs[node_id];

            ibv_qp *qp = rc->get_qp();
            ibv_sge sge;
            memset(&sge, 0, sizeof(sge));
            sge.addr = (uintptr_t)l_split_addr;
            sge.length = remote_split_size;
            sge.lkey = slab->lkey;

            ibv_send_wr wr;
            memset(&wr, 0, sizeof(wr));
            auto new_wr_id = wr_id_start++;
            wr.wr_id = new_wr_id;
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = r_split_addr;
            wr.wr.rdma.rkey = rkey;
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                DEBUG_PANIC("Failed to post send request");
            }
            // new_stripe->debug_set_rma_write_remote_object_addr(r_split_addr, i);
            // common::info("Posted send request for slab task id: %lu, wr_id: %lu, idx: %d, split: %d, %p", slab_task.slab_task_id, wr.wr_id, slot_idx, i, obj_task);
            wrid_task_map.insert({wr_id_start - 1, obj_task});
        }

        // Do EC
        uint8_t *data[ec::ec_k];
        uint8_t *parity[ec::ec_p];
        int len = remote_split_size;
        for (int i = 0; i < ec::ec_k; i++) {
            auto l_split_addr= slab_start_addr + slot_idx * object_size + i * remote_split_size;
            data[i] = reinterpret_cast<uint8_t*>(l_split_addr);
        }
        for (int i = 0; i < ec::ec_p; i++) {
            parity[i] = reinterpret_cast<uint8_t*>(local_parity_buffer[i]);
        }
        ec_encode_data(len, ec::ec_k, ec::ec_p, ec::g_tbls,data, parity);

        ibv_wc wcs[ec::ec_m];
        int complete_num = 0;
        memset(wcs, 0, sizeof(wcs));
        do {
            auto poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
            if (poll_result < 0) {
                DEBUG_PANIC("Failed to poll send cq");
            }
            for (int i = 0; i < poll_result; i++) {
                if (wcs[i].status != IBV_WC_SUCCESS) {
                    common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                    exit(1);
                }
            }
            complete_num += poll_result;
        } while (complete_num < ec::ec_k);

        // Send Parity
        for (int i = 0; i < ec::ec_p; i++) {
            auto l_split_addr= local_parity_buffer[i];
            auto r_split_addr = remote_slots[i + ec::ec_k].ptr;
            auto rkey = remote_slots[i + ec::ec_k].slab->rkey;
            auto node_id = remote_slabs[i + ec::ec_k]->get_node_id();
            auto rc = net::tl_net_res->rcs[node_id];

            ibv_qp *qp = rc->get_qp();
            ibv_sge sge;
            memset(&sge, 0, sizeof(sge));
            sge.addr = (uintptr_t)l_split_addr;
            sge.length = remote_split_size;
            sge.lkey = parity_lkeys[i];

            ibv_send_wr wr;
            memset(&wr, 0, sizeof(wr));
            auto new_wr_id = wr_id_start++;
            wr.wr_id = new_wr_id;
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = r_split_addr;
            wr.wr.rdma.rkey = rkey;
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                DEBUG_PANIC("Failed to post send request");
            }
            // common::info("Posted send request for slab task id: %lu, wr_id: %lu, idx: %d, parity: %d, %p", slab_task.slab_task_id, wr.wr_id, slot_idx, i, obj_task);
            wrid_task_map.insert({wr_id_start - 1, obj_task});
        }
        complete_num = 0;
        memset(wcs, 0, sizeof(wcs));
        do {
            auto poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
            if (poll_result < 0) {
                DEBUG_PANIC("Failed to poll send cq");
            }
            for (int i = 0; i < poll_result; i++) {
                if (wcs[i].status != IBV_WC_SUCCESS) {
                    common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                    exit(1);
                }
            }
            complete_num += poll_result;
        } while (complete_num < ec::ec_p);

        for (int i = 0; i < ec::ec_m; i++) {
            auto remote_slab = obj_task->remote_slabs[i];
            auto r_slot_idx = obj_task->idx;
            remote_slab->mark_slot(r_slot_idx);
        }

        // Set rp R bit
        new_pointer_content = 0;
        new_pointer_content = safe::RemotablePointer::set_stripe_id(new_pointer_content, obj_task->stripe_id);
        new_pointer_content = safe::RemotablePointer::set_object_slot(new_pointer_content, obj_task->idx);
        auto res = rp->cas_pointer(obj_task->rp_e_content, new_pointer_content);
        if (!res) {
            // If CAS failed, set slab->clear_slot(slot_idx)
            for (int i = 0; i < ec::ec_m; i++) {
                auto remote_slab = obj_task->remote_slabs[i];
                auto r_slot_idx = obj_task->idx;
                remote_slab->clear_slot(r_slot_idx);
            }
        }

    }
}

void Evicting::self_coding_sync(Slab *slab) {
    // For every objects on Slab, we split the object into k pieces
    // and store the k pieces in k different remote objects
    auto object_num = size_map.get_object_num_per_slab(slab->get_size_class());
    auto object_size_class = slab->get_size_class();
    auto object_size = size_map.class_to_size(object_size_class);
    auto remote_split_size = object_size / ec::ec_k;
    auto remote_split_size_class = size_map.get_size_class(remote_split_size);
    auto slab_start_addr = (uint64_t)slab->get_start_addr();
    void *local_parity_buffer[ec::ec_p];
    uint32_t parity_lkeys[ec::ec_p];
    for (int i = 0; i < ec::ec_p; i++) {
        local_parity_buffer[i] = evicting_instance->parity_slabs[i]->get_start_addr();
        parity_lkeys[i] = evicting_instance->parity_slabs[i]->lkey;
    }

    for (int slot_idx = 0; slot_idx < object_num; slot_idx++) {
        if (slab->test_slot(slot_idx) == 0) {
            // This slot is not used, skip it
            continue;
        }
        #if (BREAKDOWN_EVICTING)
            auto start_alloc_remote_object= std::chrono::high_resolution_clock::now();
        #endif
        RemoteObjectSlot remote_slots[ec::ec_m];
        memset(remote_slots, 0, sizeof(RemoteObjectSlot) * ec::ec_m);
        for (int i = 0; i < ec::ec_m; i++) {
            remote_slots[i] = evicting_instance->far_cache[i]->allocate_object_with_rkey(remote_split_size_class);
            if (remote_slots[i].ptr == 0) {
                common::error("Failed to allocate remote object from node id: %d, ip : %s", i, net::g_net_res->remote_ips[i].c_str());
                DEBUG_PANIC("Failed to allocate remote object");
                exit(1);
            }
        }
        #if (BREAKDOWN_EVICTING)
            auto end_alloc_remote_object= std::chrono::high_resolution_clock::now();
            auto alloc_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_alloc_remote_object - start_alloc_remote_object);
            cur_breakdown.allocate_remote_slab += alloc_duration.count();
        #endif

        // Allocate a new stripe
        uint32_t objects_offset[ec::ec_k];
        uint32_t parity_offset[ec::ec_p];
        Slab *remote_slabs[ec::ec_m];
        for (int i = 0; i < ec::ec_k; i++) {
            objects_offset[i] = remote_slots[i].slot_idx;
            remote_slabs[i] = remote_slots[i].slab;
        }

        for (int i = ec::ec_k; i < ec::ec_m; i++) {
            parity_offset[i - ec::ec_k] = remote_slots[i].slot_idx;
            remote_slabs[i] = remote_slots[i].slab;
        }

        auto new_stripe = new ec::ObjectStripe(ec::ec_k, objects_offset, ec::ec_p, parity_offset, remote_slabs);

        #if (BREAKDOWN_EVICTING)
            auto start_set_evicting = std::chrono::high_resolution_clock::now();
        #endif

        // Get the object pointer
        auto object_ptr = slab_start_addr + slot_idx * object_size;
        uint64_t object_content = *(uint64_t *)object_ptr;
        safe::RemotablePointer *rp = (safe::RemotablePointer *)object_content;
        auto pointer_content = rp->load_pointer();
        auto addr_from_rp = pointer_content & safe::RemotablePointer::address_mask;
        // DEBUG
        {
            new_stripe->debug_set_rp((uint64_t)rp);
            DEBUG_ASSERT(addr_from_rp == object_ptr, "Object pointer should be the same");
        }

        // Set Object Pointer E bit
        auto retry = 0;
        uint64_t new_pointer_content = 0;
        while (evicting_termination == 0) {
            if (retry) {
                pointer_content = rp->load_pointer();
            }
            if (pointer_content & safe::RemotablePointer::evicting_mask || pointer_content & safe::RemotablePointer::moving_mask) {
                DEBUG_PANIC("M/E bit should not be set");
            }

            // If A bit set
            if(pointer_content & safe::RemotablePointer::access_mask) {
                retry = 1;
                continue;
            }

            new_pointer_content = pointer_content | safe::RemotablePointer::evicting_mask;
            if (!rp->cas_pointer(pointer_content, new_pointer_content)) {
                retry = 1;
                continue;
            }
            break;
        }
        #if (BREAKDOWN_EVICTING)
            auto end_set_pointer_evicting = std::chrono::high_resolution_clock::now();
            auto set_pointer_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_set_pointer_evicting - start_set_evicting);
            cur_breakdown.set_pointer_evicting += set_pointer_duration.count();
        #endif

        // Send data splits
        for (int i = 0; i < ec::ec_k; i++) {
            auto l_split_addr= slab_start_addr + slot_idx * object_size + i * remote_split_size;
            auto r_split_addr = remote_slots[i].ptr;
            auto rkey = remote_slots[i].slab->rkey;
            auto node_id = remote_slabs[i]->get_node_id();
            auto rc = net::tl_net_res->rcs[node_id];

            ibv_qp *qp = rc->get_qp();
            ibv_sge sge;
            memset(&sge, 0, sizeof(sge));
            sge.addr = (uintptr_t)l_split_addr;
            sge.length = remote_split_size;
            sge.lkey = slab->lkey;

            ibv_send_wr wr;
            memset(&wr, 0, sizeof(wr));
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = r_split_addr;
            wr.wr.rdma.rkey = rkey;
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                DEBUG_PANIC("Failed to post send request");
            }
            // new_stripe->debug_set_rma_write_remote_object_addr(r_split_addr, i);
        }
        #if (BREAKDOWN_EVICTING)
            auto end_send_data_reqs = std::chrono::high_resolution_clock::now();
            auto send_data_reqs_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_send_data_reqs - end_set_pointer_evicting);
            cur_breakdown.send_data_reqs += send_data_reqs_duration.count();
        #endif

        // Do EC
        uint8_t *data[ec::ec_k];
        uint8_t *parity[ec::ec_p];
        int len = remote_split_size;
        for (int i = 0; i < ec::ec_k; i++) {
            auto l_split_addr= slab_start_addr + slot_idx * object_size + i * remote_split_size;
            data[i] = reinterpret_cast<uint8_t*>(l_split_addr);
        }
        for (int i = 0; i < ec::ec_p; i++) {
            parity[i] = reinterpret_cast<uint8_t*>(local_parity_buffer[i]);
        }
        ec_encode_data(len, ec::ec_k, ec::ec_p, ec::g_tbls,data, parity);

        #if (BREAKDOWN_EVICTING)
            auto end_do_ec = std::chrono::high_resolution_clock::now();
            auto do_ec_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_do_ec - end_send_data_reqs);
            cur_breakdown.do_ec += do_ec_duration.count();
        #endif

        // Wait for data splits
        ibv_wc wcs[ec::ec_m];
        int complete_num = 0;
        memset(wcs, 0, sizeof(wcs));
        do {
            auto poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
            if (poll_result < 0) {
                DEBUG_PANIC("Failed to poll send cq");
            }
            for (int i = 0; i < poll_result; i++) {
                if (wcs[i].status != IBV_WC_SUCCESS) {
                    common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                    exit(1);
                }
            }
            complete_num += poll_result;
        } while (complete_num < ec::ec_k);
        #if (BREAKDOWN_EVICTING)
            auto end_wait_data_reqs = std::chrono::high_resolution_clock::now();
            auto wait_data_reqs_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_wait_data_reqs - end_do_ec);
            cur_breakdown.wait_data_reqs += wait_data_reqs_duration.count();
        #endif

        // Send Parity
        for (int i = 0; i < ec::ec_p; i++) {
            auto l_split_addr= local_parity_buffer[i];
            auto r_split_addr = remote_slots[i + ec::ec_k].ptr;
            auto rkey = remote_slots[i + ec::ec_k].slab->rkey;
            auto node_id = remote_slabs[i + ec::ec_k]->get_node_id();
            auto rc = net::tl_net_res->rcs[node_id];

            ibv_qp *qp = rc->get_qp();
            ibv_sge sge;
            memset(&sge, 0, sizeof(sge));
            sge.addr = (uintptr_t)l_split_addr;
            sge.length = remote_split_size;
            sge.lkey = parity_lkeys[i];

            ibv_send_wr wr;
            memset(&wr, 0, sizeof(wr));
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.opcode = IBV_WR_RDMA_WRITE;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = r_split_addr;
            wr.wr.rdma.rkey = rkey;
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                DEBUG_PANIC("Failed to post send request");
            }
        }

        memset(wcs, 0, sizeof(wcs));
        complete_num = 0;
        do {
            auto poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_p, wcs);
            if (poll_result < 0) {
                DEBUG_PANIC("Failed to poll send cq");
            }
            for (int i = 0; i < poll_result; i++) {
                if (wcs[i].status != IBV_WC_SUCCESS) {
                    common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                    exit(1);
                }
            }
            complete_num += poll_result;
        } while (complete_num < ec::ec_p);

        #if (BREAKDOWN_EVICTING)
            auto end_transfer_parity = std::chrono::high_resolution_clock::now();
            auto transfer_parity_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_transfer_parity - end_wait_data_reqs);
            cur_breakdown.transfer_parity += transfer_parity_duration.count();
        #endif

        // Set Object Pointer R bit
        uint64_t r_pointer_content = 0;
        // Set the object slot to the slab id.
        r_pointer_content = safe::RemotablePointer::set_stripe_id(r_pointer_content, new_stripe->get_stripe_id());
        // Set the object slot to the object slot.
        r_pointer_content = safe::RemotablePointer::set_object_slot(r_pointer_content, slot_idx);
        auto res = rp->cas_pointer(new_pointer_content, r_pointer_content);
        if (!res) {
            // If CAS failed, set slab->set_slot(slot_idx)
            slab->clear_slot(slot_idx);
        }
        { // DEBUG
            rp->r_slab_ = remote_slabs[0];
            rp->r_offset = remote_slots[0].slot_idx;
        }
        #if (BREAKDOWN_EVICTING)
            auto end_set_pointer_remote = std::chrono::high_resolution_clock::now();
            auto set_pointer_remote_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_set_pointer_remote - end_transfer_parity);
            cur_breakdown.set_pointer_remote += set_pointer_remote_duration.count();
        #endif
    }
}

/*
    1. Find the largest k-slabs-set from the global slab list
    2. Evict the slab to remote node
    3. Check if free page ratio is lower than 0.9
    4. if yes, return
*/
void Evicting::evict_non_cold_slabs(int size_class) {
    // Find one cold slab from the global slab list
    // int evicted_limit = 16 * MiB / mm::page_size_;
    int evicted_limit = 512 * KiB / mm::page_size_;
    int evcited = 0;
    int if_async = 0;
    int async_batch_num = 1, async_stripe_num = 1;
    current_size_class = size_class;
    if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING_ASYNC) {
        if_async = 1;
        int object_size = size_map.class_to_size(size_class);
        int object_num_per_slab = size_map.get_object_num_per_slab(size_class);
        int split_size = object_size / ec::ec_k;
        int split_size_class = size_map.get_size_class(split_size);
        int split_num_per_slab = size_map.get_object_num_per_slab(split_size_class);
        int slab_set_object_num = async_batch_num * object_num_per_slab;
        int stripe_set_object_num = async_stripe_num * split_num_per_slab;
        while (slab_set_object_num > stripe_set_object_num) {
            async_stripe_num++;
            stripe_set_object_num = async_stripe_num * split_num_per_slab;
        }
        while (slab_set_object_num < stripe_set_object_num) {
            async_batch_num++;
            slab_set_object_num = async_batch_num * object_num_per_slab;
        }
        if (slab_set_object_num > stripe_set_object_num) {
            async_batch_num --;
            slab_set_object_num = async_batch_num * object_num_per_slab;
        }
        // common::info("Evicting async batch num: %d, stripe num: %d, object num per slab: %d, split num per slab: %d",
        //     async_batch_num, async_stripe_num, object_num_per_slab, split_num_per_slab);
    } else if (coding_method(size_class) == CodingMethod::CROSS_CODING_ASYNC) {
        if_async = 1;
    } else if (coding_method(size_class) == CodingMethod::NON_FT) {
        // if_async = 1;
    }
    int counter = 0;
    while (!evicting_termination) {
        counter++;
        int batch_num = 0;
        if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING) {
            batch_num = 1;
        } else if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING_ASYNC) {
            // batch_num = ec::ec_k;
            batch_num = async_batch_num;
        } else if (coding_method(size_class) == CodingMethod::NON_FT) {
            batch_num = ec::ec_k;
        } else if (coding_method(size_class) == CodingMethod::REP3) {
            batch_num = 1;
        } else {
            batch_num = ec::ec_k;
        }
        #if (BREAKDOWN_EVICTING)
            auto cur = std::chrono::high_resolution_clock::now();
        #endif
        auto res = global_slab_cache.batch_remove_tail_normal_small_object_slab(size_class, batch_num, cold_slabs_batch);
        if (!res) {
            break;
        }
        debug_remove_slab_num += batch_num * size_map.class_to_pages(size_class);
        #if (BREAKDOWN_EVICTING)
            auto cur1 = std::chrono::high_resolution_clock::now();
            auto fetch_slab = std::chrono::duration_cast<std::chrono::nanoseconds>(cur1 - cur);
            cur_breakdown.get_evicting_slab += fetch_slab.count();
        #endif

        auto page_num = cold_slabs_batch[0]->get_num_pages();
        if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING) {
            self_coding_sync(cold_slabs_batch[0]);
        } else if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING_ASYNC) {
            if (async_stripe_num != 1) {
                common::error("Size class: %d, async stripe num: %d", size_class, async_stripe_num);
                DEBUG_PANIC("Unimplemented stripe num > 1");
            }
            std::vector<Slab*> cold_slabs;
            for (int i = 0; i < batch_num; i++) {
                cold_slabs.push_back(cold_slabs_batch[i]);
            }
            self_coding_multi_slabs_async(cold_slabs);
        }
        else if (coding_method(size_class) == CodingMethod::NON_FT) {
            non_ft_evict(cold_slabs_batch, batch_num);
            // non_ft_evict_async(cold_slabs_batch, batch_num);
        }
        else if (coding_method(size_class) == CodingMethod::REP3) {
            for (int i = 0; i < batch_num; i++) {
                rep3_evict(cold_slabs_batch);
            }
        } else if (coding_method(size_class) == CodingMethod::CROSS_CODING_ASYNC) {
            cross_coding_async(cold_slabs_batch, batch_num);
        } else if (coding_method(size_class) == CodingMethod::CROSS_CODING) {
            cross_coding(cold_slabs_batch, batch_num);
        } else {
            DEBUG_PANIC("");
        }

        if (!if_async) {
            // Update the slab status
            for (int i = 0; i < batch_num; i++) {
                auto slab = cold_slabs_batch[i];
                // Return the slab to pageheap
                debug_evict_release_slab_num += slab->get_num_pages();
                l_pageheap->release_slab(slab);
            }
        } else {
            if (counter % 1000 == 0) {
                // common::info("%d %d", debug_on_going_stripe, debug_done_stripe);
            }
            // self_coding_poll_cq();
            // wait_all_reqs_complete();
        }

        auto used_page_ratio = l_pageheap->get_used_page_ratio();
        evcited += batch_num * page_num;
        if (evcited >= evicted_limit || used_page_ratio < 0.95) {
            break;
        }
    }
    if (if_async) {
        wait_all_reqs_complete();
    }
}


/*
    1. Find one cold slab from the global slab list
    2. Evict cold slab to remote node
    3. Update RemotablePointers
    4. Return the slab to pageheap
*/
int Evicting::evicting_one_size_class(int size_class) {
    // Find one cold slab from the global slab list
    int evcited = 0;
    int if_async = 0;
    int async_batch_num = 1, async_stripe_num = 1;
    current_size_class = size_class;
    if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING_ASYNC) {
        if_async = 1;
        int object_size = size_map.class_to_size(size_class);
        int object_num_per_slab = size_map.get_object_num_per_slab(size_class);
        int split_size = object_size / ec::ec_k;
        int split_size_class = size_map.get_size_class(split_size);
        int split_num_per_slab = size_map.get_object_num_per_slab(split_size_class);
        int slab_set_object_num = async_batch_num * object_num_per_slab;
        int stripe_set_object_num = async_stripe_num * split_num_per_slab;
        while (slab_set_object_num > stripe_set_object_num) {
            async_stripe_num++;
            stripe_set_object_num = async_stripe_num * split_num_per_slab;
        }
        while (slab_set_object_num < stripe_set_object_num) {
            async_batch_num++;
            slab_set_object_num = async_batch_num * object_num_per_slab;
        }
        if (slab_set_object_num > stripe_set_object_num) {
            async_batch_num --;
            slab_set_object_num = async_batch_num * object_num_per_slab;
        }
        // common::info("Evicting async batch num: %d, stripe num: %d, object num per slab: %d, split num per slab: %d",
        //     async_batch_num, async_stripe_num, object_num_per_slab, split_num_per_slab);
    } else if (coding_method(size_class) == CodingMethod::CROSS_CODING_ASYNC) {
        if_async = 1;
    } else if (coding_method(size_class) == CodingMethod::NON_FT) {
        // if_async = 1;
    }
    int counter = 0;
    while (!evicting_termination) {
        counter ++;
        int batch_num = 0;
        if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING) {
            batch_num = 1;
        } else if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING_ASYNC) {
            // batch_num = ec::ec_k;
            batch_num = async_batch_num;
        } else if (coding_method(size_class) == CodingMethod::NON_FT) {
            batch_num = ec::ec_k;
        } else if (coding_method(size_class) == CodingMethod::REP3) {
            batch_num = 1;
        } else if (coding_method(size_class) == CodingMethod::CROSS_CODING_ASYNC) {
            batch_num = ec::ec_k;
        } else {
            batch_num = ec::ec_k;
        }
        #if (BREAKDOWN_EVICTING)
            auto cur = std::chrono::high_resolution_clock::now();
        #endif
        auto res = global_slab_cache.batch_remove_tail_cold_small_object_slab(size_class, batch_num, cold_slabs_batch);
        if (!res) {
            break;
        }
        debug_remove_slab_num += batch_num * size_map.class_to_pages(size_class);
        #if (BREAKDOWN_EVICTING)
            auto cur1 = std::chrono::high_resolution_clock::now();
            auto fetch_slab = std::chrono::duration_cast<std::chrono::nanoseconds>(cur1 - cur);
            cur_breakdown.get_evicting_slab += fetch_slab.count();
        #endif

        auto page_num = cold_slabs_batch[0]->get_num_pages();
        if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING) {
            self_coding_sync(cold_slabs_batch[0]);
        } else if (safe::get_granularity() == safe::object_granularity && coding_method(size_class) == CodingMethod::SELF_CODING_ASYNC) {
            if (async_stripe_num != 1) {
                common::error("Size class: %d, async stripe num: %d", size_class, async_stripe_num);
                DEBUG_PANIC("Unimplemented stripe num > 1");
            }
            std::vector<Slab*> cold_slabs;
            for (int i = 0; i < batch_num; i++) {
                cold_slabs.push_back(cold_slabs_batch[i]);
            }
            self_coding_multi_slabs_async(cold_slabs);
        } else if (coding_method(size_class) == CodingMethod::NON_FT) {
            non_ft_evict(cold_slabs_batch, batch_num);
            // non_ft_evict_async(cold_slabs_batch, batch_num);
        } else if (coding_method(size_class) == CodingMethod::REP3) {
            DEBUG_ASSERT(batch_num == 1, "");
            for (int i = 0; i < batch_num; i++) {
                rep3_evict(cold_slabs_batch);
            }
        } else if (coding_method(size_class) == CodingMethod::CROSS_CODING_ASYNC) {
            cross_coding_async(cold_slabs_batch, batch_num);
        } else if (coding_method(size_class) == CodingMethod::CROSS_CODING) {
            cross_coding(cold_slabs_batch, batch_num);
        } else {
            DEBUG_PANIC("");
        }

        if (!if_async) {
            // Update the slab status
            for (int i = 0; i < batch_num; i++) {
                auto slab = cold_slabs_batch[i];
                // Return the slab to pageheap
                debug_evict_release_slab_num += slab->get_num_pages();
                l_pageheap->release_slab(slab);
            }
        } else {
            if (counter % 1000 == 0) {
                // common::info("%d %d", debug_on_going_stripe, debug_done_stripe);
            }
            // self_coding_poll_cq();
            // wait_all_reqs_complete();
        }

        evcited += batch_num * page_num;
        auto used_page_ratio = l_pageheap->get_used_page_ratio();
        if (used_page_ratio < THRESHOLD) {
            break;
        }
    }
    if (if_async) {
        // Wait all async requests to complete
        wait_all_reqs_complete();
    }
    return evcited;
}

void Evicting::wait_all_reqs_complete() {
    while (on_flight_reqs > 0) {
        if (coding_method(current_size_class) == CodingMethod::SELF_CODING_ASYNC) {
            evicting_instance->self_coding_poll_cq();
        } else if (coding_method(current_size_class) == CodingMethod::CROSS_CODING_ASYNC) {
            evicting_instance->cross_coding_poll_cq();
        } else if (coding_method(current_size_class) == CodingMethod::NON_FT) {
            evicting_instance->non_ft_poll_cq();
        } else {
            DEBUG_PANIC("");
        }
    }
}

void Evicting::evict_cold_slabs_set(Slab **slabs, Slab **remote_slabs, uint64_t *remote_slab_id) {
    #if (BREAKDOWN_EVICTING)
        auto start_evicting_cold_slabs = std::chrono::high_resolution_clock::now();
    #endif
    // Set E bit to slabs
    auto data_slab_num = ec::ec_k;
    auto size_class = slabs[0]->get_size_class();
    auto object_num = size_map.get_object_num_per_slab(size_class);
    std::vector<safe::RemotablePointer*> rps;
    std::vector<uint64_t> e_pointer_contents; // Pointer contents with E bit set
    rps.resize(object_num * data_slab_num);
    e_pointer_contents.resize(object_num * data_slab_num);

    for (int i = 0; i < data_slab_num; i++) {
        auto slab = slabs[i];
        for (int j = 0; j < object_num; j++) {
            if (slab->test_slot(j) == 0) {
                rps[i * object_num + j] = nullptr;
                continue;
            }
            // Get RemotablePointer from reverse_pointer_map
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
            uint64_t obj_content = *(uint64_t*)obj_addr;
            auto rp_from_objmeta = reinterpret_cast<safe::RemotablePointer*>(obj_content);
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                auto it = safe::reverse_pointer_map.find(obj_addr);
                if (it == safe::reverse_pointer_map.end()) {
                    if (slab->test_slot(j) == 0) {
                        pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                        rps[i * object_num + j] = nullptr;
                        // common::info("Empty slot in evicting slab %p slot %d", slab, j);
                        continue;
                    }
                    common::debug("Object num per slab: %d", object_num);
                    common::debug("Slot : %d", slab->test_slot(j));
                    DEBUG_PANIC("Failed to find RemotablePointer in reverse_pointer_map");
                    pthread_spin_unlock(&safe::reverse_pointer_map_lock);
                    rps[i * object_num + j] = nullptr;
                    continue;
                }
                auto rp_from_map = it->second;
                DEBUG_ASSERT(rp_from_map == rp_from_objmeta, "RemotablePointer is not the same");
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            #endif

            auto rp = rp_from_objmeta;
            auto addr_from_pointer = rp->load_pointer() & safe::RemotablePointer::address_mask;
            if (addr_from_pointer != (uint64_t)obj_addr) {
                common::error("RemotablePointer address is not the same, expected: %p, got: %p", obj_addr, (void*)addr_from_pointer);
                common::error("Pointer Content: %lx", rp->load_pointer());
                DEBUG_PANIC("RemotablePointer address is not the same");
            }
            rps[i * object_num + j] = rp;

            // Set E bit
            while (evicting_termination == 0) {
                auto pointer_content = rp->load_pointer();
                if (pointer_content & safe::RemotablePointer::evicting_mask || pointer_content & safe::RemotablePointer::moving_mask) {
                    DEBUG_PANIC("M/E bit should not be set");
                }

                // If A bit set
                if(pointer_content & safe::RemotablePointer::access_mask) {
                    continue;
                }

                auto new_pointer_content = pointer_content | safe::RemotablePointer::evicting_mask;
                if (!rp->cas_pointer(pointer_content, new_pointer_content)) {
                    continue;
                }
                e_pointer_contents[i * object_num + j] = new_pointer_content;
                break;
            }
        }
    }
    #if (BREAKDOWN_EVICTING)
        auto cur1 = std::chrono::high_resolution_clock::now();
        auto set_pointer_evicting = std::chrono::duration_cast<std::chrono::nanoseconds>(cur1 - start_evicting_cold_slabs);
        cur_breakdown.set_pointer_evicting = set_pointer_evicting.count();
    #endif
    // Evict cold slabs to remote node
    for (int i = 0; i < data_slab_num; i++) {
        auto slab = slabs[i];
        auto remote_slab = remote_slabs[i];
        auto r_slab_id = remote_slab_id[i];
        auto remote_node_id = remote_slab->get_node_id();
        auto rc = net::tl_net_res->rcs[remote_node_id];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)slab->get_start_addr();
        sge.length = slab->get_num_pages() * mm::page_size_;
        sge.lkey = slab->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)remote_slab->get_start_addr();
        wr.wr.rdma.rkey = remote_slab->rkey;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }
        debug_evict_used += slab->get_num_pages() * mm::page_size_;
    }
    #if (BREAKDOWN_EVICTING)
        auto cur2 = std::chrono::high_resolution_clock::now();
        auto send_data_reqs = std::chrono::duration_cast<std::chrono::nanoseconds>(cur2 - cur1);
        cur_breakdown.send_data_reqs = send_data_reqs.count();
    #endif

    // Do Erasure Coding
    uint8_t *data[ec::ec_k];
    uint8_t *parity[ec::ec_p];
    int len = slabs[0]->get_num_pages() * mm::page_size_;
    for (int i = 0; i < ec::ec_k; i++) {
        data[i] = reinterpret_cast<uint8_t*>(slabs[i]->get_start_addr());
    }
    for (int i = ec::ec_k; i < ec::ec_m; i++) {
        parity[i - ec::ec_k] = reinterpret_cast<uint8_t*>(slabs[i]->get_start_addr());
    }

    ec_encode_data(len, ec::ec_k, ec::ec_p, ec::g_tbls,data, parity);

    #if (BREAKDOWN_EVICTING)
        auto cur3 = std::chrono::high_resolution_clock::now();
        auto do_ec = std::chrono::duration_cast<std::chrono::nanoseconds>(cur3 - cur2);
        cur_breakdown.do_ec = do_ec.count();
    #endif

    #if (BREAKDOWN_EVICTING)
        auto cur4 = std::chrono::high_resolution_clock::now();
        auto wait_data_reqs = std::chrono::duration_cast<std::chrono::nanoseconds>(cur4 - cur3);
        cur_breakdown.wait_data_reqs = wait_data_reqs.count();
    #endif

    // Send p parity
    auto parity_num = ec::ec_p;
    for (int i = 0; i < parity_num; i++) {
        auto slab = slabs[i + ec::ec_k];
        auto remote_slab = remote_slabs[i + ec::ec_k];
        auto r_slab_id = remote_slab_id[i + ec::ec_k];
        auto remote_node_id = remote_slab->get_node_id();
        auto rc = net::tl_net_res->rcs[remote_node_id];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)slab->get_start_addr();
        sge.length = slabs[0]->get_num_pages() * mm::page_size_;
        sge.lkey = slab->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)remote_slab->get_start_addr();
        wr.wr.rdma.rkey = remote_slab->rkey;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }
        debug_evict_used += slab->get_num_pages() * mm::page_size_;
    }

    // Poll send completion
    // Wait for all send requests to complete
    ibv_wc wcs[16];
    int poll_result;
    int complete_num = 0;
    memset(wcs, 0, sizeof(wcs));
    do {
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_m, wcs);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
        }
        complete_num += poll_result;
    } while (complete_num < ec::ec_m);

    #if (BREAKDOWN_EVICTING)
        auto cur5 = std::chrono::high_resolution_clock::now();
        auto transfer_parity = std::chrono::duration_cast<std::chrono::nanoseconds>(cur5 - cur4);
        cur_breakdown.transfer_parity = transfer_parity.count();
    #endif

    // Update RemotablePointers to remote slab
    for (int i = 0; i < data_slab_num; i++) {
        auto slab = slabs[i];
        auto remote_slab = remote_slabs[i];
        auto r_slab_id = remote_slab_id[i];
        auto object_num = size_map.get_object_num_per_slab(size_class);
        for (int j = 0; j < object_num; j++) {
            auto rp = rps[i * object_num + j];
            if (rp == nullptr) {
                continue;
            }
            auto key = (r_slab_id << 13) | j;
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
                safe::remote_reverse_pointer_map[key] = rp;
                pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);
            #endif

            // Set reverse_pointer_map
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
            #if (DEBUG_OBJ_METADATA)
                pthread_spin_lock(&safe::reverse_pointer_map_lock);
                safe::reverse_pointer_map.erase(obj_addr);
                pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            #endif

            // Set remote slab bitmap
            remote_slab->mark_slot(j);

            uint64_t r_pointer_content = 0;
            // Set the object slot to the slab id.
            r_pointer_content = safe::RemotablePointer::set_slab_id(r_pointer_content, r_slab_id);
            // Set the object slot to the object slot.
            r_pointer_content = safe::RemotablePointer::set_object_slot(r_pointer_content, j);
            auto res = rp->cas_pointer(e_pointer_contents[i * object_num + j], r_pointer_content);
            if (!res) {
                remote_slab->clear_slot(j);
                #if (DEBUG_OBJ_METADATA)
                    pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
                    safe::remote_reverse_pointer_map.erase(key);
                    pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);
                #endif
                continue;
            }
            #if (BREAKDOWN_EXP)
                rp->swap_out_object_record();
            #endif
        }
    }

    // Mark all Parity slabs slots
    for (int i = ec::ec_k; i < ec::ec_m; i++) {
        auto remote_slab = remote_slabs[i];
        auto object_num = size_map.get_object_num_per_slab(size_class);
        for (int j = 0; j < object_num; j++) {
            remote_slab->mark_slot(j);
        }
    }

    #if (BREAKDOWN_EVICTING)
        auto cur6 = std::chrono::high_resolution_clock::now();
        auto set_pointer_remote = std::chrono::duration_cast<std::chrono::nanoseconds>(cur6 - cur5);
        cur_breakdown.set_pointer_remote = set_pointer_remote.count();
    #endif
}

} // namespace mm