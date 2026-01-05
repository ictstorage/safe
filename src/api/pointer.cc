#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/macros.hh"
#include "mm/evicting.hh"
#include "mm/global_slab_cache.hh"
#include "mm/page.hh"
#include "mm/sizemap.hh"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <isa-l/erasure_code.h>
#include <memory>
#include <pthread.h>
#include <sys/types.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>
#include "mm/mm.hh"
#include "mm/slab.hh"
#include "mm/thread_slab_cache.hh"
#include "net/net_resource.hh"
#include "safe_config.hh"
#include "swap/ec_stripe.hh"

namespace safe {

#define BREAKDOW_POINTER_SET 0
int RELEASE_SLAB_ON_SWAPPING = 0;
int if_release_stripe = 0;
uint64_t RemotablePointer::address_prefix = 0;
Granularity granularity_ = slab_granularity;
bool set_hole_on_swapping = true;
volatile int pointer_exit_flag = 0;
std::atomic<uint64_t> swap_in_amount{0};

// Used for debugging obj metadata
#if (DEBUG_OBJ_METADATA)
    pthread_spinlock_t reverse_pointer_map_lock;
    std::unordered_map<void*, RemotablePointer*> reverse_pointer_map;
    // For object on remote node
    pthread_spinlock_t remote_reverse_pointer_map_lock;
    // Slab ID << 13 + Object Slot -> RemotablePointer *
    std::unordered_map<uint64_t, RemotablePointer*> remote_reverse_pointer_map;
#endif

#if (BREAKDOW_POINTER_SET)
    struct breakdown_pointer_set {
        int get_remotable_pointer = 0;
        int cas_pointer = 0;
        int set_reverse_pointer = 0;
        int mark_slot = 0;
    };

    pthread_spinlock_t breakdown_pointer_set_spin_lock;
    std::vector<struct breakdown_pointer_set> breakdown_pointer_set_lats;
#endif

#if (BREAKDOWN_EXP)
volatile int breakdown_exp_stop__ = 0;
// Lock free queue
std::vector <RemoteDereferenceBreakDown>* remote_dereference_breakdown_per_thread;
thread_local int breakdown_exp_thread_id = -1;
int breakdown_exp_thread_num;
union slab_access_stat {
    struct swap_in_slab {
        int slab_size;
        std::atomic<int> access_size;
        int swap_in_slab_latency;
        int first_time_latency;
    } swap_in_slab;
    struct swap_in_object {
        std::atomic<int> accumulated_access_latency;
    } swap_in_object;
};
using slab_access_stat_map = std::unordered_map<uint64_t, slab_access_stat *>;
std::vector<slab_access_stat_map *> slab_access_stats_per_thread;
std::vector<std::vector<uint32_t>> swapped_in_object_access_latency;
slab_access_stat_map gl_slab_access_stats;
std::vector<uint32_t> swapped_in_object_access_latency_total_;
#endif

volatile int eval = 0;

bool degraded_read_mode = false;
int failure_node_id_ = -1;
void set_degraded_read_mode(bool degraded, int failure_node_id) { degraded_read_mode = degraded; failure_node_id_ = failure_node_id;}
bool is_degraded_read() { return degraded_read_mode;}
int get_failure_node_id() {
    if (!degraded_read_mode) {
        DEBUG_PANIC("Degraded read mode is not enabled");
    }
    return failure_node_id_;
}

void dump_breakdown() {
    common::info("Swap-in Amount: %lu", swap_in_amount.load());
    common::info("Evict Amount: %lu", mm::get_evict_amount());
    common::info("Evict Time: %lu ms", mm::get_evict_time() / 1000 / 1000);
#if (BREAKDOWN_EXP)
    breakdown_exp_stop__ = 1;
    usleep(1000 * 1000);
    // Open file for writing
    common::info("Dumping remote dereference breakdown");
    FILE *fp = fopen("remote_dereference_breakdown.txt", "w");
    if (fp == nullptr) {
        common::error("Failed to open file for writing");
        return;
    }

    // Write breakdown data to file
    int line_total = 0;
    int line_written = 0;
    for (int i = 0; i < breakdown_exp_thread_num; i++) {
        line_total += remote_dereference_breakdown_per_thread[i].size();
    }
    for (int i = 0;; i ++) {
        auto done = 0;
        for (int j = 0; j < breakdown_exp_thread_num; j++) {
            if (i >= remote_dereference_breakdown_per_thread[j].size()) {
                done ++;
                continue;
            }
            auto breakdown = remote_dereference_breakdown_per_thread[j][i];
            fprintf(fp, "%u %u %u %u %u %u %u %u %u %u %d\n",
                breakdown.get_slab,
                breakdown.wait_memory_free,
                breakdown.slab_allocation,
                breakdown.slab_transfer,
                breakdown.do_ec,
                breakdown.pointer_set_local,
                breakdown.put_slab_into_global_list,
                breakdown.release_resource,
                breakdown.local_dereference,
                breakdown.total,
                breakdown.size_class);
            line_written ++;
            if (line_written % 2000000 == 0) {
                common::info("Dumping remote dereference breakdown, %d/%d", line_written, line_total);
            }
        }
        if (done == breakdown_exp_thread_num) {
            break;
        }
    }
    fclose(fp);
    common::info("Dumped remote dereference breakdown");

    common::info("Dump slab access stats");
    FILE *fp2 = fopen("slab_access_stats.txt", "w");
    if (fp2 == nullptr) {
        common::error("Failed to open file for writing");
        return;
    }

    // Merge slab access stats per thread to global slab access stats
    for (int i = 0; i < breakdown_exp_thread_num; i++) {
        auto slab_access_stats_td = *slab_access_stats_per_thread[i];
        for (const auto &it : slab_access_stats_td) {
            auto slab_stat = it.second;
            auto slab_id = it.first;
            auto it2 = gl_slab_access_stats.find(slab_id);
            if (it2 == gl_slab_access_stats.end()) {
                gl_slab_access_stats[slab_id] = slab_stat;
            } else {
                DEBUG_ASSERT(slab_id == it2->first, "Slab ID should be the same");
                it2->second->swap_in_object.accumulated_access_latency += slab_stat->swap_in_object.accumulated_access_latency.load();
                delete slab_stat;
            }
        }

        for (auto it : swapped_in_object_access_latency) {
            swapped_in_object_access_latency_total_.insert(swapped_in_object_access_latency_total_.end(), it.begin(), it.end());
        }
    }

    std::sort(swapped_in_object_access_latency_total_.begin(), swapped_in_object_access_latency_total_.end());
    // Print Mean, P50, P90, P95, P99, P99.9
    if (swapped_in_object_access_latency_total_.size() > 0) {
        uint64_t sum = 0;
        for (auto lat : swapped_in_object_access_latency_total_) {
            sum += lat;
        }
        auto mean = sum / swapped_in_object_access_latency_total_.size();
        auto p50 = swapped_in_object_access_latency_total_[swapped_in_object_access_latency_total_.size() * 50 / 100];
        auto p90 = swapped_in_object_access_latency_total_[swapped_in_object_access_latency_total_.size() * 90 / 100];
        auto p95 = swapped_in_object_access_latency_total_[swapped_in_object_access_latency_total_.size() * 95 / 100];
        auto p99 = swapped_in_object_access_latency_total_[swapped_in_object_access_latency_total_.size() * 99 / 100];
        auto p999 = swapped_in_object_access_latency_total_[swapped_in_object_access_latency_total_.size() * 999 / 1000];
        common::info("Swapped in object access latency (us), mean: %lu, p50: %u, p90: %u, p95: %u, p99: %u, p99.9: %u, count: %lu",
            mean, p50, p90, p95, p99, p999, swapped_in_object_access_latency_total_.size());
    } else {
        common::info("No swapped in object access latency recorded");
    }

    for (const auto &it : gl_slab_access_stats) {
        auto slab_stat = it.second;
        if (granularity_ == slab_granularity) {
            fprintf(fp2, "%lu %d %d %d %d\n", it.first, slab_stat->swap_in_slab.slab_size,
                    slab_stat->swap_in_slab.access_size.load(), slab_stat->swap_in_slab.swap_in_slab_latency, slab_stat->swap_in_slab.first_time_latency);
        } else {
            // Object granularity
            fprintf(fp2, "%lu %d\n", it.first, slab_stat->swap_in_object.accumulated_access_latency.load());
        }
    }

    exit(0);
#endif

    #if (BREAKDOW_POINTER_SET)
        common::info("Dumping pointer set breakdown");
        FILE *fp = fopen("pointer_set_breakdown.txt", "w");
        if (fp == nullptr) {
            common::error("Failed to open file for writing");
            return;
        }

        // Write breakdown data to file
        pthread_spin_lock(&breakdown_pointer_set_spin_lock);
        for (const auto &breakdown : breakdown_pointer_set_lats) {
            fprintf(fp, "%d %d %d %d\n", breakdown.get_remotable_pointer, breakdown.cas_pointer, breakdown.set_reverse_pointer, breakdown.mark_slot);
        }
        fclose(fp);
        exit(0);
    #endif
}

// Object is not placed in global list for filtering and evicting
mm::Object tmp_buffer[ec::ec_k];

// Called by user threads
void swap_in_init() {
    #if (BREAKDOWN_EXP)
    static std::atomic<int> td_id_getter{0};
    int id = td_id_getter.fetch_add(1);
    breakdown_exp_thread_id = id;
    #endif
}

void global_pointer_init(int thread_num) {
    if (is_degraded_read()) {
        for (int i = 0; i < ec::ec_k; i++) {
            auto s = mm::l_pageheap->allocate_slab(mm::size_map.get_size_class_num() - 1);
            tmp_buffer[i] = mm::Object{s->get_start_addr(), s->lkey};
            DEBUG_ASSERT(tmp_buffer[i].ptr, "Failed to allocate parity buffer");
        }
    }
#if (BREAKDOWN_EXP)
    remote_dereference_breakdown_per_thread = new std::vector<RemoteDereferenceBreakDown>[thread_num];
    breakdown_exp_thread_num = thread_num;
    for (int i = 0; i < thread_num; i++) {
        auto slab_access_stats = new slab_access_stat_map;
        slab_access_stats_per_thread.push_back(slab_access_stats);
        swapped_in_object_access_latency.push_back(std::vector<uint32_t>());
    }
#endif

    #if (BREAKDOW_POINTER_SET)
        if (pthread_spin_init(&breakdown_pointer_set_spin_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
            DEBUG_PANIC("Failed to initialize lock");
        }
    #endif

    #if (DEBUG_OBJ_METADATA)
        if (pthread_spin_init(&reverse_pointer_map_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
            DEBUG_PANIC("Failed to initialize reverse pointer map lock");
        }
        reverse_pointer_map.clear();
        if (pthread_spin_init(&remote_reverse_pointer_map_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
            DEBUG_PANIC("Failed to initialize remote reverse pointer map lock");
        }
        remote_reverse_pointer_map.clear();
    #endif
}

#if (BREAKDOWN_EXP)
    void swap_in_slab_record(uint64_t slab_id, uint32_t size_class) {
        if(UNLIKELY(breakdown_exp_thread_id == -1)) {
            DEBUG_PANIC("Thread ID not set");
        }

        auto it = slab_access_stats_per_thread[breakdown_exp_thread_id]->find(slab_id);
        if (it == slab_access_stats_per_thread[breakdown_exp_thread_id]->end()) {
            auto slab_stat = new slab_access_stat;
            memset(slab_stat, 0, sizeof(slab_access_stat));
            slab_stat->swap_in_slab.slab_size = mm::size_map.class_to_pages(size_class) * mm::page_size_;
            slab_access_stats_per_thread[breakdown_exp_thread_id]->insert({slab_id, slab_stat});
        }
    }

    void RemotablePointer::swap_in_object_record(uint64_t slab_id) {
        if_swapped_in = true;
        swap_in_slab_id = slab_id;
        if_accessed_after_swap_in = false;
    }
    void RemotablePointer::access_swap_in_object_record(uint32_t access_latency) {
        if (if_swapped_in && !if_accessed_after_swap_in) {
            slab_access_stat* slab_stat = nullptr;
            auto &l_stats = *slab_access_stats_per_thread[breakdown_exp_thread_id];
            auto it = l_stats.find(swap_in_slab_id);
            auto cur1 = std::chrono::high_resolution_clock::now();
            if (it != l_stats.end()) {
                slab_stat = it->second;
            } else {
                // Create a new slab access stat
                slab_stat = new slab_access_stat;
                memset(slab_stat, 0, sizeof(slab_access_stat));
                slab_stat->swap_in_slab.slab_size = mm::size_map.class_to_pages(size_class_) * mm::page_size_;
                l_stats.insert({swap_in_slab_id, slab_stat});
            }

            if (granularity_ == slab_granularity) {
                slab_stat->swap_in_slab.access_size += mm::size_map.class_to_size(size_class_);
                DEBUG_ASSERT(slab_stat->swap_in_slab.access_size <= slab_stat->swap_in_slab.slab_size, "Access size should not exceed slab size");
                slab_stat->swap_in_slab.swap_in_slab_latency += access_latency;
                if (slab_stat->swap_in_slab.first_time_latency == 0) {
                    slab_stat->swap_in_slab.first_time_latency = access_latency;
                } else {
                    // common::info("%d", access_latency);
                }
            } else {
                // slab_stat->swap_in_object.accumulated_access_latency += access_latency;
                slab_stat->swap_in_object.accumulated_access_latency += access_latency;
            }
            if_accessed_after_swap_in = true;
            swapped_in_object_access_latency[breakdown_exp_thread_id].push_back(access_latency);
        }
    }
#endif

RemotablePointer::RemotablePointer(void* object_addr, uint32_t size_class) {
    // Reserve 48 bit of address space for object address
    if (address_prefix == 0) {
        address_prefix = reinterpret_cast<uint64_t>(object_addr) & ~address_mask;
    }
    DEBUG_ASSERT(address_prefix == (reinterpret_cast<uint64_t>(object_addr) & ~address_mask), "Address prefix inconsistent");
    uint64_t _addr = reinterpret_cast<uint64_t>(object_addr) & address_mask;
    // Set hotness byte to 0
    _addr = set_hotness_byte(_addr, 0);
    pointer_.store(_addr | present_mask);

    DEBUG_ASSERT(~(pointer_ & access_mask), "Access bit should not be set");
    DEBUG_ASSERT(pointer_ & present_mask, "Present bit should be set");
    DEBUG_ASSERT(~(pointer_ & moving_mask), "Moving bit should not be set");
    DEBUG_ASSERT(~(pointer_ & evicting_mask), "Evicting bit should not be set");
    DEBUG_ASSERT(get_hotness_byte(pointer_) == 0, "Hotness byte should be 0");
    size_class_ = size_class;

    #if (DEBUG_OBJ_METADATA)
        pthread_spin_lock(&reverse_pointer_map_lock);
        reverse_pointer_map[object_addr] = this;
        pthread_spin_unlock(&reverse_pointer_map_lock);
    #endif

    // Set first 8byte of object to this address
    uint64_t *content = reinterpret_cast<uint64_t*>(object_addr);
    *content = (uint64_t)this;
    // common::info("Write %lx %lx", object_addr, *content);
}

RemotablePointer::~RemotablePointer() {
    free();
}

bool check_timeout(std::chrono::high_resolution_clock::time_point start, uint32_t timeout) {
    auto end = std::chrono::high_resolution_clock::now();
    // get elapsed time in us
    auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    if (elapsed_us.count() > timeout) {
        common::error("Dereference timeout %d us", elapsed_us.count());
        return true;
    }
    return false;
}

void RemotablePointer::fetch_remote_object_self_coding_degraded(ec::stripe_id_t stripe_id,
    std::chrono::high_resolution_clock::time_point start,
#if (BREAKDOWN_EXP)
    uint32_t remote_dereference_timeout, int failure_node_id, RemoteDereferenceBreakDown &breakdown) {
#else
    uint32_t remote_dereference_timeout, int failure_node_id) {
#endif
    #if (BREAKDOWN_EXP)
        auto start_get_stripe = std::chrono::high_resolution_clock::now();
    #endif
    // 1. Get stripe metadata from stripe_map
    ec::ObjectStripe *stripe = nullptr;
    void *local_obj_addr = nullptr;
    uint32_t local_object_lkey = 0;
    auto object_size = mm::size_map.class_to_size(size_class_);
    mm::Slab *remote_slabs[ec::ec_m];
    uint32_t remote_offset[ec::ec_m];

    stripe = ec::object_stripe_find_and_remove(stripe_id);
    if (stripe == nullptr) {
        common::error("Failed to find stripe in stripe_map");
        DEBUG_PANIC("Failed to find stripe in stripe_map");
        return;
    }
    // debug
    {
        DEBUG_ASSERT(stripe->debug_get_rp() == (uint64_t)this, "Stripe should be the same");
    }
    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i] = stripe->get_slab(i);
        if (remote_slabs[i] == nullptr) {
            common::error("Failed to find slab in stripe, remote slab is null");
            DEBUG_PANIC("Failed to find slab in stripe, remote slab is null");
            return;
        }
        auto stat = remote_slabs[i]->get_stat();
        if (stat != mm::SlabStatus::REMOTE
            && stat != mm::SlabStatus::PARITY
            && stat != mm::SlabStatus::THREAD_LOCAL) {
            common::error("Failed to find slab in stripe, remote slab status: %d", stat);
        }
        if (i < ec::ec_k) {
            remote_offset[i] = stripe->get_object_offset(i);
        } else {
            remote_offset[i] = stripe->get_parity_offset(i - ec::ec_k);
        }
    }
    #if (BREAKDOWN_EXP)
        auto end_get_stripe = std::chrono::high_resolution_clock::now();
        breakdown.get_slab += std::chrono::duration_cast<std::chrono::nanoseconds>(end_get_stripe - start_get_stripe).count();
    #endif

    // 2. Allocate an object in threadlocal cache
    #if (BREAKDOWN_EXP)
        mm::breakdown_memory_alloc alloc_breakdown;
        memset(&alloc_breakdown, 0, sizeof(mm::breakdown_memory_alloc));
        auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_, &alloc_breakdown);
        uint64_t alloc_time = std::chrono::duration_cast<std::chrono::nanoseconds>(alloc_breakdown.end_alloc - alloc_breakdown.start_alloc).count();
        breakdown.slab_allocation += (alloc_time - alloc_breakdown.wait_time);
        breakdown.wait_memory_free += alloc_breakdown.wait_time;
    #else
        auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_);
    #endif
    DEBUG_ASSERT(obj_.ptr, "Failed to allocate object in thread local slab cache");
    local_obj_addr = obj_.ptr;
    local_object_lkey = obj_.lkey;

    // 3. Send ec::ec_k rdma_read requests to remote nodes
    #if (BREAKDOWN_EXP)
        auto start_slab_transfer = std::chrono::high_resolution_clock::now();
    #endif
    uint64_t remote_splits[ec::ec_k];
    uint32_t remote_split_rkeys[ec::ec_k];
    uint64_t remote_parity;
    uint32_t remote_parity_rkey;
    int remote_nodes_id[ec::ec_k];
    auto split_size_class= stripe->get_slab(0)->get_size_class();
    auto split_size = object_size / ec::ec_k;
    { // Check
        auto split_size_class_should = mm::size_map.get_size_class(split_size);
        DEBUG_ASSERT(split_size_class == split_size_class_should, "Split size class should be the same");
    }
    // Remote slab object slot may be larger than split size
    for (int i = 0; i < ec::ec_k; i++) {
        auto slab_start_addr = remote_slabs[i]->get_start_addr();
        auto slot_size = mm::size_map.class_to_size(split_size_class);
        remote_splits[i] = (uint64_t)slab_start_addr + remote_offset[i] * slot_size;
        remote_split_rkeys[i] = stripe->get_slab(i)->rkey;
        remote_nodes_id[i] = stripe->get_slab(i)->get_node_id();
    }
    {
        auto slot_size = mm::size_map.class_to_size(split_size_class);
        remote_parity = (uint64_t)(remote_slabs[ec::ec_k]->get_start_addr()) + remote_offset[ec::ec_k] * slot_size;
        remote_parity_rkey = stripe->get_slab(ec::ec_k)->rkey;
    }
    int remote_parity_node_id = stripe->get_slab(ec::ec_k)->get_node_id();

    for (int i = 0; i < ec::ec_k + 1; i++) {
        if (i == failure_node_id) {
            continue; // Skip the failed node
        }
        uintptr_t l_addr = 0;
        uint32_t lkey = 0;
        int remote_node_id = -1;
        uint64_t remote_addr__ = 0;
        uint32_t remote_rkey__ = 0;
        if (i < ec::ec_k) {
            l_addr = (uintptr_t)local_obj_addr + i * split_size;
            lkey = local_object_lkey;
            remote_node_id = remote_nodes_id[i];
            remote_addr__ = remote_splits[i];
            remote_rkey__ = remote_split_rkeys[i];
        } else {
            l_addr = (uintptr_t)tmp_buffer[0].ptr;
            lkey = tmp_buffer[0].lkey;
            remote_node_id = remote_parity_node_id;
            remote_addr__ = remote_parity;
            remote_rkey__ = remote_parity_rkey;
        }
        auto rc = net::tl_net_res->rcs[remote_node_id];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = l_addr;
        sge.length = split_size;
        sge.lkey = lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_READ;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = remote_addr__;
        wr.wr.rdma.rkey = remote_rkey__;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
            return;
        }
    }

    // 4. Poll send cq for completion
    ibv_wc wcs[ec::ec_k];
    memset(wcs, 0, sizeof(wcs));
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < ec::ec_k) {
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
        if (poll_result < 0) {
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
    }

    #if (BREAKDOWN_EXP)
        auto end_slab_transfer = std::chrono::high_resolution_clock::now();
        breakdown.slab_transfer += std::chrono::duration_cast<std::chrono::nanoseconds>(end_slab_transfer - start_slab_transfer).count();
    #endif
    // Do EC
    u_char *recov[ec::ec_k];
    u_char *corrupted[1];
    for (int i = 0, j = 0; i < ec::ec_k; i++) {
        if (i == failure_node_id) {
            // Skip the failed node
            corrupted[0] = (u_char *)local_obj_addr + i * split_size;
            continue;
        }
        recov[j++] = (u_char *)local_obj_addr + i * split_size;
    }
    recov[ec::ec_k - 1] = (u_char *)tmp_buffer[0].ptr;
    ec_encode_data(split_size, ec::ec_k, 1, ec::g_de_tbls, recov, corrupted);

    uint64_t rma_read_content = *(uint64_t *)local_obj_addr;
    if (rma_read_content != (uint64_t)this) {
        common::error("Failed to read object, content: %lx, this: %lx", rma_read_content, (uint64_t)this);
        // for (int i = 0; i < ec::ec_k; i++) {
        //     common::error("Write to %lx, read to %lx", stripe->debug_get_rma_write_remote_object_addr(i), remote_splits[i]);
        // }
        // Print remote slab and offset
        common::error("This Remote slabs: %p, offset : %d", r_slab_, r_offset);
        auto rp_read_from = reinterpret_cast<RemotablePointer*>(rma_read_content);
        common::error("Read Remote slabs: %p, offset : %d", rp_read_from->r_slab_, rp_read_from->r_offset);
        DEBUG_PANIC("Failed to read object");
    }
    #if (BREAKDOWN_EXP)
        auto end_ec = std::chrono::high_resolution_clock::now();
        breakdown.do_ec += std::chrono::duration_cast<std::chrono::nanoseconds>(end_ec - end_slab_transfer).count();
    #endif

    // 5. Set the object pointer to the local object
    uint64_t cur_pointer_content = pointer_.load();
    if (cur_pointer_content & present_mask) {
        DEBUG_PANIC("Pointer should not be present now");
    }
    auto new_pointer_content = reinterpret_cast<uint64_t>(local_obj_addr) & address_mask;
    new_pointer_content |= present_mask;
    auto res = cas_pointer(cur_pointer_content, new_pointer_content);
    if (!res) {
        common::error("Failed to set pointer content, cur: %lx, new: %lx", cur_pointer_content, new_pointer_content);
        DEBUG_PANIC("Failed to set pointer content");
    }
    #if (BREAKDOWN_EXP)
        auto pointer_set_end= std::chrono::high_resolution_clock::now();
        breakdown.pointer_set_local += std::chrono::duration_cast<std::chrono::nanoseconds>(pointer_set_end - end_ec).count();
    #endif

    // 6. Free remote objects and free stripe metadata
    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i]->clear_slot(remote_offset[i]);
        // Slab Status can be THREAD_LOCAL or REMOTE
        // If THREAD_LOCAL, it means the slab is stilled used for object allocation
        if (remote_slabs[i]->is_empty()
            && (remote_slabs[i]->get_stat() == mm::SlabStatus::REMOTE
            || remote_slabs[i]->get_stat() == mm::SlabStatus::PARITY)) {
            if (RELEASE_SLAB_ON_SWAPPING){
                // Release the slab to page heaps
                mm::r_pageheaps[remote_slabs[i]->get_node_id()]->release_slab(remote_slabs[i]);
            }
        }
    }
    delete stripe;
    #if (BREAKDOWN_EXP)
        breakdown.release_resource += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::high_resolution_clock::now() - pointer_set_end).count();
    #endif
}

void RemotablePointer::fetch_remote_object_self_coding_with_slab_stripe_degraded(ec::stripe_id_t stripe_id, int idx,
    std::chrono::high_resolution_clock::time_point start, uint32_t remote_dereference_timeout, int failure_node_id) {
    #if (BREAKDOWN_EXP)
        auto start_get_stripe = std::chrono::high_resolution_clock::now();
    #endif
    // 1. Get stripe metadata from stripe_map
    ec::SlabStripe *stripe = nullptr;
    void *local_obj_addr = nullptr;
    uint32_t local_object_lkey = 0;
    auto object_size = mm::size_map.class_to_size(size_class_);
    mm::Slab *remote_slabs[ec::ec_m];
    uint32_t remote_offset[ec::ec_m];
    stripe = ec::slab_stripe_find(stripe_id);
    if (stripe == nullptr) {
        common::error("Failed to find stripe in stripe_map");
        DEBUG_PANIC("Failed to find stripe in stripe_map");
        return;
    }
    if (stripe_id != stripe->get_stripe_id()) {
        common::error("Stripe ID mismatch, expected: %lu, got: %lu", stripe_id, stripe->get_stripe_id());
        DEBUG_PANIC("Stripe ID mismatch");
        return;
    }

    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i] = stripe->get_slab(i);
        DEBUG_ASSERT(remote_slabs[i], "Failed to find slab in stripe, remote slab is null");
        remote_offset[i] = idx;
    }

    // 2. Allocate an object in threadlocal cache
    auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_);
    DEBUG_ASSERT(obj_.ptr, "Failed to allocate object in thread local slab cache");
    local_obj_addr = obj_.ptr;
    local_object_lkey = obj_.lkey;

    // 3. Send ec::ec_k rdma_read requests to remote nodes
    uint64_t remote_splits[ec::ec_k];
    uint32_t remote_split_rkeys[ec::ec_k];
    int remote_nodes_id[ec::ec_k];
    if (stripe_id != stripe->get_stripe_id()) {
        common::error("Stripe ID mismatch, expected: %lu, got: %lu", stripe_id, stripe->get_stripe_id());
        DEBUG_PANIC("Stripe ID mismatch");
        return;
    }
    auto split_size_class= remote_slabs[0]->get_size_class();
    auto split_size = mm::size_map.class_to_size(split_size_class);
    auto actual_split_size = object_size / ec::ec_k;

    for (int i = 0; i < ec::ec_k; i++) {
        auto slab_start_addr = remote_slabs[i]->get_start_addr();
        remote_splits[i] = (uint64_t)slab_start_addr + remote_offset[i] * split_size;
        remote_split_rkeys[i] = remote_slabs[i]->rkey;
        remote_nodes_id[i] = remote_slabs[i]->get_node_id();
    }

    for (int i = 0; i < ec::ec_k; i++) {
        auto rc = net::tl_net_res->rcs[remote_nodes_id[i]];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)local_obj_addr + i * actual_split_size;
        sge.length = actual_split_size;
        sge.lkey = local_object_lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_READ;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = remote_splits[i];
        wr.wr.rdma.rkey = remote_split_rkeys[i];
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
            return;
        }
    }

    // 4. Poll send cq for completion
    ibv_wc wcs[ec::ec_k];
    memset(wcs, 0, sizeof(wcs));
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < ec::ec_k) {
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                DEBUG_PANIC("Failed to send memory request while swap in");
            }
            complete_num++;
        }
    }
    uint64_t rma_read_content = *(uint64_t *)local_obj_addr;
    if (rma_read_content != (uint64_t)this) {
        common::error("Failed to read object, content: %lx, this: %lx", rma_read_content, (uint64_t)this);
        common::error("%p == %lx", this, this->pointer_.load());
        common::error("Size class: %d", this->get_size_class());
        common::error("Stripe ID: %lu, idx %d", stripe_id, idx);
        RemotablePointer *rp_read_from = reinterpret_cast<RemotablePointer*>(rma_read_content);
        if (rp_read_from == nullptr) {
            common::error("Read null pointer");
            auto cur_pointer_content = this->pointer_.load();
            common::error("%p == %lx", this, cur_pointer_content);
            auto stripe_id_from_pointer = get_stripe_id(cur_pointer_content);
            common::error("Stripe ID from pointer: %lu", cur_pointer_content);
        } else {
            // Print rp_read_from content
            auto rp_read_from_pointer_content = rp_read_from->pointer_.load();
            auto cur_pointer_content = this->pointer_.load();
            common::error("%p == %lx", rp_read_from, rp_read_from_pointer_content);
            common::error("%p == %lx", this, cur_pointer_content);
            auto stripe_id_from_content = get_stripe_id(rp_read_from_pointer_content);
            auto stripe_id_from_pointer = get_stripe_id(cur_pointer_content);
            common::error("Stripe ID from content: %lu", stripe_id_from_content);
            common::error("Stripe ID from pointer: %lu", cur_pointer_content);
        }
        DEBUG_PANIC("Failed to read object");
    }

    // Do EC
    u_char *recov[ec::ec_k];
    u_char *corrupted[1];
    for (int i = 0, j = 0; i < ec::ec_k; i++) {
        if (i == failure_node_id) {
            // Skip the failed node
            corrupted[0] = (u_char *)tmp_buffer[0].ptr;
            continue;
        }
        recov[j++] = (u_char *)local_obj_addr + i * actual_split_size;
    }
    recov[ec::ec_k - 1] = (u_char *)tmp_buffer[1].ptr;
    ec_encode_data(actual_split_size, ec::ec_k, 1, ec::g_de_tbls, recov, corrupted);

    // 5. Set the object pointer to the local object
    uint64_t cur_pointer_content = pointer_.load();
    if (cur_pointer_content & present_mask) {
        DEBUG_PANIC("Pointer should not be present now");
    }
    auto new_pointer_content = reinterpret_cast<uint64_t>(local_obj_addr) & address_mask;
    new_pointer_content |= present_mask;
    auto res = cas_pointer(cur_pointer_content, new_pointer_content);
    if (!res) {
        common::error("Failed to set pointer content, cur: %lx, new: %lx", cur_pointer_content, new_pointer_content);
        DEBUG_PANIC("Failed to set pointer content");
    }

        // Clear remote slabs slots
    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i]->clear_slot(remote_offset[i]);
        if (set_hole_on_swapping) {
            auto stat = remote_slabs[i]->get_stat();
            if (stat == mm::SlabStatus::REMOTE || stat == mm::SlabStatus::PARITY) {
                if (remote_slabs[i]->is_empty()) {
                    // auto __slab = mm::find_slab_and_remove(remote_slab_id);
                    // DEBUG_ASSERT(__slab == slab_remote, "Slab should be the same");
                    if (RELEASE_SLAB_ON_SWAPPING){
                        // Release the slab to page heaps
                        mm::r_pageheaps[i]->release_slab(remote_slabs[i]);
                    }
                }
            }
        }
    }
}


#if (BREAKDOWN_EXP)
void RemotablePointer::fetch_remote_object_self_coding_with_slab_stripe(ec::stripe_id_t stripe_id, int idx,
    std::chrono::high_resolution_clock::time_point start, uint32_t remote_dereference_timeout, RemoteDereferenceBreakDown &breakdown) {
#else
void RemotablePointer::fetch_remote_object_self_coding_with_slab_stripe(ec::stripe_id_t stripe_id, int idx,
    std::chrono::high_resolution_clock::time_point start, uint32_t remote_dereference_timeout) {
#endif
    #if (BREAKDOWN_EXP)
        auto start_get_stripe = std::chrono::high_resolution_clock::now();
    #endif
    // 1. Get stripe metadata from stripe_map
    ec::SlabStripe *stripe = nullptr;
    void *local_obj_addr = nullptr;
    uint32_t local_object_lkey = 0;
    auto object_size = mm::size_map.class_to_size(size_class_);
    mm::Slab *remote_slabs[ec::ec_m];
    uint32_t remote_offset[ec::ec_m];
    stripe = ec::slab_stripe_find(stripe_id);
    if (stripe == nullptr) {
        common::error("Failed to find stripe in stripe_map");
        DEBUG_PANIC("Failed to find stripe in stripe_map");
        return;
    }
    if (stripe_id != stripe->get_stripe_id()) {
        common::error("Stripe ID mismatch, expected: %lu, got: %lu", stripe_id, stripe->get_stripe_id());
        DEBUG_PANIC("Stripe ID mismatch");
        return;
    }

    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i] = stripe->get_slab(i);
        DEBUG_ASSERT(remote_slabs[i], "Failed to find slab in stripe, remote slab is null");
        remote_offset[i] = idx;
    }
    #if (BREAKDOWN_EXP)
        auto end_get_stripe = std::chrono::high_resolution_clock::now();
        breakdown.get_slab += std::chrono::duration_cast<std::chrono::nanoseconds>(end_get_stripe - start_get_stripe).count();
    #endif

    // 2. Allocate an object in threadlocal cache
    #if (BREAKDOWN_EXP)
        mm::breakdown_memory_alloc alloc_breakdown;
        memset(&alloc_breakdown, 0, sizeof(mm::breakdown_memory_alloc));
        auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_, &alloc_breakdown);
        uint64_t alloc_time = std::chrono::duration_cast<std::chrono::nanoseconds>(alloc_breakdown.end_alloc - alloc_breakdown.start_alloc).count();
        breakdown.slab_allocation += (alloc_time - alloc_breakdown.wait_time);
        breakdown.wait_memory_free += alloc_breakdown.wait_time;
    #else
        auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_);
    #endif
    DEBUG_ASSERT(obj_.ptr, "Failed to allocate object in thread local slab cache");
    local_obj_addr = obj_.ptr;
    local_object_lkey = obj_.lkey;

    // 3. Send ec::ec_k rdma_read requests to remote nodes
    #if (BREAKDOWN_EXP)
        auto start_slab_transfer = std::chrono::high_resolution_clock::now();
    #endif
    uint64_t remote_splits[ec::ec_k];
    uint32_t remote_split_rkeys[ec::ec_k];
    int remote_nodes_id[ec::ec_k];
    if (stripe_id != stripe->get_stripe_id()) {
        common::error("Stripe ID mismatch, expected: %lu, got: %lu", stripe_id, stripe->get_stripe_id());
        DEBUG_PANIC("Stripe ID mismatch");
        return;
    }
    auto split_size_class= remote_slabs[0]->get_size_class();
    auto split_size = mm::size_map.class_to_size(split_size_class);
    auto actual_split_size = object_size / ec::ec_k;

    for (int i = 0; i < ec::ec_k; i++) {
        auto slab_start_addr = remote_slabs[i]->get_start_addr();
        remote_splits[i] = (uint64_t)slab_start_addr + remote_offset[i] * split_size;
        remote_split_rkeys[i] = remote_slabs[i]->rkey;
        remote_nodes_id[i] = remote_slabs[i]->get_node_id();
    }

    for (int i = 0; i < ec::ec_k; i++) {
        auto rc = net::tl_net_res->rcs[remote_nodes_id[i]];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)local_obj_addr + i * actual_split_size;
        sge.length = actual_split_size;
        sge.lkey = local_object_lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_READ;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = remote_splits[i];
        wr.wr.rdma.rkey = remote_split_rkeys[i];
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
            return;
        }
    }

    // 4. Poll send cq for completion
    ibv_wc wcs[ec::ec_k];
    memset(wcs, 0, sizeof(wcs));
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < ec::ec_k) {
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                DEBUG_PANIC("Failed to send memory request while swap in");
            }
            complete_num++;
        }
    }
    uint64_t rma_read_content = *(uint64_t *)local_obj_addr;
    if (rma_read_content != (uint64_t)this) {
        common::error("Failed to read object, content: %lx, this: %lx", rma_read_content, (uint64_t)this);
        common::error("%p == %lx", this, this->pointer_.load());
        common::error("Size class: %d", this->get_size_class());
        common::error("Stripe ID: %lu, idx %d", stripe_id, idx);
        RemotablePointer *rp_read_from = reinterpret_cast<RemotablePointer*>(rma_read_content);
        if (rp_read_from == nullptr) {
            common::error("Read null pointer");
            auto cur_pointer_content = this->pointer_.load();
            common::error("%p == %lx", this, cur_pointer_content);
            auto stripe_id_from_pointer = get_stripe_id(cur_pointer_content);
            common::error("Stripe ID from pointer: %lu", cur_pointer_content);
        } else {
            // Print rp_read_from content
            auto rp_read_from_pointer_content = rp_read_from->pointer_.load();
            auto cur_pointer_content = this->pointer_.load();
            common::error("%p == %lx", rp_read_from, rp_read_from_pointer_content);
            common::error("%p == %lx", this, cur_pointer_content);
            auto stripe_id_from_content = get_stripe_id(rp_read_from_pointer_content);
            auto stripe_id_from_pointer = get_stripe_id(cur_pointer_content);
            common::error("Stripe ID from content: %lu", stripe_id_from_content);
            common::error("Stripe ID from pointer: %lu", cur_pointer_content);
        }
        DEBUG_PANIC("Failed to read object");
    }
    #if (BREAKDOWN_EXP)
        auto end_slab_transfer = std::chrono::high_resolution_clock::now();
        breakdown.slab_transfer += std::chrono::duration_cast<std::chrono::nanoseconds>(end_slab_transfer - start_slab_transfer).count();
        breakdown.do_ec = 0;
    #endif

    // 5. Set the object pointer to the local object
    uint64_t cur_pointer_content = pointer_.load();
    if (cur_pointer_content & present_mask) {
        DEBUG_PANIC("Pointer should not be present now");
    }
    auto new_pointer_content = reinterpret_cast<uint64_t>(local_obj_addr) & address_mask;
    new_pointer_content |= present_mask;
    auto res = cas_pointer(cur_pointer_content, new_pointer_content);
    if (!res) {
        common::error("Failed to set pointer content, cur: %lx, new: %lx", cur_pointer_content, new_pointer_content);
        DEBUG_PANIC("Failed to set pointer content");
    }
    #if (BREAKDOWN_EXP)
        auto pointer_set_end= std::chrono::high_resolution_clock::now();
        breakdown.pointer_set_local += std::chrono::duration_cast<std::chrono::nanoseconds>(pointer_set_end - end_slab_transfer).count();
    #endif

    // Clear remote slabs slots
    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i]->clear_slot(remote_offset[i]);
        if (set_hole_on_swapping) {
            auto stat = remote_slabs[i]->get_stat();
            if (stat == mm::SlabStatus::REMOTE || stat == mm::SlabStatus::PARITY) {
                if (remote_slabs[i]->is_empty()) {
                    // auto __slab = mm::find_slab_and_remove(remote_slab_id);
                    // DEBUG_ASSERT(__slab == slab_remote, "Slab should be the same");
                    if (RELEASE_SLAB_ON_SWAPPING){
                        // Release the slab to page heaps
                        mm::r_pageheaps[i]->release_slab(remote_slabs[i]);
                    }
                }
            }
        }
    }
    #if (BREAKDOWN_EXP)
        breakdown.release_resource += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::high_resolution_clock::now() - pointer_set_end).count();
    #endif
}

void RemotablePointer::fetch_remote_object_self_coding(ec::stripe_id_t stripe_id,
    std::chrono::high_resolution_clock::time_point start,
#if (BREAKDOWN_EXP)
    uint32_t remote_dereference_timeout, RemoteDereferenceBreakDown &breakdown) {
#else
    uint32_t remote_dereference_timeout) {
#endif

    #if (BREAKDOWN_EXP)
        auto start_get_stripe = std::chrono::high_resolution_clock::now();
    #endif
    // 1. Get stripe metadata from stripe_map
    ec::ObjectStripe *stripe = nullptr;
    void *local_obj_addr = nullptr;
    uint32_t local_object_lkey = 0;
    auto object_size = mm::size_map.class_to_size(size_class_);
    mm::Slab *remote_slabs[ec::ec_m];
    uint32_t remote_offset[ec::ec_m];

    stripe = ec::object_stripe_find_and_remove(stripe_id);
    if (stripe == nullptr) {
        common::error("Failed to find stripe in stripe_map");
        DEBUG_PANIC("Failed to find stripe in stripe_map");
        return;
    }
    // debug
    {
        DEBUG_ASSERT(stripe->debug_get_rp() == (uint64_t)this, "Stripe should be the same");
    }
    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i] = stripe->get_slab(i);
        if (remote_slabs[i] == nullptr) {
            common::error("Failed to find slab in stripe, remote slab is null");
            DEBUG_PANIC("Failed to find slab in stripe, remote slab is null");
            return;
        }
        auto stat = remote_slabs[i]->get_stat();
        if (stat != mm::SlabStatus::REMOTE
            && stat != mm::SlabStatus::PARITY
            && stat != mm::SlabStatus::THREAD_LOCAL) {
            common::error("Failed to find slab in stripe, remote slab status: %d", stat);
        }
        if (i < ec::ec_k) {
            remote_offset[i] = stripe->get_object_offset(i);
        } else {
            remote_offset[i] = stripe->get_parity_offset(i - ec::ec_k);
        }
    }
    #if (BREAKDOWN_EXP)
        auto end_get_stripe = std::chrono::high_resolution_clock::now();
        breakdown.get_slab += std::chrono::duration_cast<std::chrono::nanoseconds>(end_get_stripe - start_get_stripe).count();
    #endif

    // 2. Allocate an object in threadlocal cache
    #if (BREAKDOWN_EXP)
        mm::breakdown_memory_alloc alloc_breakdown;
        memset(&alloc_breakdown, 0, sizeof(mm::breakdown_memory_alloc));
        auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_, &alloc_breakdown);
        uint64_t alloc_time = std::chrono::duration_cast<std::chrono::nanoseconds>(alloc_breakdown.end_alloc - alloc_breakdown.start_alloc).count();
        breakdown.slab_allocation += (alloc_time - alloc_breakdown.wait_time);
        breakdown.wait_memory_free += alloc_breakdown.wait_time;
    #else
        auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_);
    #endif
    DEBUG_ASSERT(obj_.ptr, "Failed to allocate object in thread local slab cache");
    local_obj_addr = obj_.ptr;
    local_object_lkey = obj_.lkey;


    // 3. Send ec::ec_k rdma_read requests to remote nodes
    #if (BREAKDOWN_EXP)
        auto start_transfer = std::chrono::high_resolution_clock::now();
    #endif
    uint64_t remote_splits[ec::ec_k];
    uint32_t remote_split_rkeys[ec::ec_k];
    int remote_nodes_id[ec::ec_k];
    auto split_size_class= stripe->get_slab(0)->get_size_class();
    auto split_size = object_size / ec::ec_k;
    { // Check
        auto split_size_class_should = mm::size_map.get_size_class(split_size);
        DEBUG_ASSERT(split_size_class == split_size_class_should, "Split size class should be the same");
    }
    // Remote slab object slot may be larger than split size
    for (int i = 0; i < ec::ec_k; i++) {
        auto slab_start_addr = remote_slabs[i]->get_start_addr();
        auto slot_size = mm::size_map.class_to_size(split_size_class);
        remote_splits[i] = (uint64_t)slab_start_addr + remote_offset[i] * slot_size;
        remote_split_rkeys[i] = stripe->get_slab(i)->rkey;
        remote_nodes_id[i] = stripe->get_slab(i)->get_node_id();
    }

    for (int i = 0; i < ec::ec_k; i++) {
        auto rc = net::tl_net_res->rcs[remote_nodes_id[i]];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)local_obj_addr + i * split_size;
        sge.length = split_size;
        sge.lkey = local_object_lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_READ;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = remote_splits[i];
        wr.wr.rdma.rkey = remote_split_rkeys[i];
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
            return;
        }
    }

    // 4. Poll send cq for completion
    ibv_wc wcs[ec::ec_k];
    memset(wcs, 0, sizeof(wcs));
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < ec::ec_k) {
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
        if (poll_result < 0) {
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
    }
    uint64_t rma_read_content = *(uint64_t *)local_obj_addr;
    if (rma_read_content != (uint64_t)this) {
        common::error("Failed to read object, content: %lx, this: %lx", rma_read_content, (uint64_t)this);
        for (int i = 0; i < ec::ec_k; i++) {
            // common::error("Write to %lx, read to %lx", stripe->debug_get_rma_write_remote_object_addr(i), remote_splits[i]);
        }
        common::error("This Remote slabs: %p, offset : %d", r_slab_, r_offset);
        auto rp_read_from = reinterpret_cast<RemotablePointer*>(rma_read_content);
        common::error("Read Remote slabs: %p, offset : %d", rp_read_from->r_slab_, rp_read_from->r_offset);
        DEBUG_PANIC("Failed to read object");
    }
    #if (BREAKDOWN_EXP)
        auto end_transfer = std::chrono::high_resolution_clock::now();
        breakdown.slab_transfer += std::chrono::duration_cast<std::chrono::nanoseconds>(end_transfer - start_transfer).count();
    #endif

    // 5. Set the object pointer to the local object
    uint64_t cur_pointer_content = pointer_.load();
    if (cur_pointer_content & present_mask) {
        DEBUG_PANIC("Pointer should not be present now");
    }
    auto new_pointer_content = reinterpret_cast<uint64_t>(local_obj_addr) & address_mask;
    new_pointer_content |= present_mask;
    auto res = cas_pointer(cur_pointer_content, new_pointer_content);
    if (!res) {
        common::error("Failed to set pointer content, cur: %lx, new: %lx", cur_pointer_content, new_pointer_content);
        DEBUG_PANIC("Failed to set pointer content");
    }
    #if (BREAKDOWN_EXP)
        auto pointer_set_end= std::chrono::high_resolution_clock::now();
        breakdown.pointer_set_local += std::chrono::duration_cast<std::chrono::nanoseconds>(pointer_set_end - end_transfer).count();
    #endif

    // 6. Free remote objects and free stripe metadata
    for (int i = 0; i < ec::ec_m; i++) {
        remote_slabs[i]->clear_slot(remote_offset[i]);
        // Slab Status can be THREAD_LOCAL or REMOTE
        // If THREAD_LOCAL, it means the slab is stilled used for object allocation
        if (remote_slabs[i]->is_empty()
            && (remote_slabs[i]->get_stat() == mm::SlabStatus::REMOTE
            || remote_slabs[i]->get_stat() == mm::SlabStatus::PARITY)) {
            if (RELEASE_SLAB_ON_SWAPPING){
                // Release the slab to page heaps
                mm::r_pageheaps[remote_slabs[i]->get_node_id()]->release_slab(remote_slabs[i]);
            }
        }
    }
    delete stripe;
    #if (BREAKDOWN_EXP)
        breakdown.release_resource += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::high_resolution_clock::now() - pointer_set_end).count();
    #endif
}


// Access remote object by fetching a single object
#if (BREAKDOWN_EXP)
void RemotablePointer::fetch_remote_object_cross_coding(uint64_t remote_slab_id, uint32_t offset,
    std::chrono::high_resolution_clock::time_point start,
    uint32_t remote_dereference_timeout, RemoteDereferenceBreakDown &breakdown) {
#else
void RemotablePointer::fetch_remote_object_cross_coding(uint64_t remote_slab_id, uint32_t offset,
    std::chrono::high_resolution_clock::time_point start,
    uint32_t remote_dereference_timeout) {
#endif
    // Get slab metadata from slabid_to_slab_map
    #if (BREAKDOWN_EXP)
        auto start_get_slab = std::chrono::high_resolution_clock::now();
    #endif

    auto slab_remote = mm::find_slab(remote_slab_id);
    if (slab_remote == nullptr) {
        DEBUG_PANIC("Failed to find slab in slabid_to_slab_map");
    }

    // Wait slab status to be REMOTE
    while(true) {
        auto s = slab_remote->get_stat();
        if (s == mm::SlabStatus::REMOTE) {
            break;
        }

        if (check_timeout(start, remote_dereference_timeout)) {
            common::info("Remote Dereference timeout, slab id: %lu", remote_slab_id);
            DEBUG_PANIC("Remote Dereference timeout");
            return;
        }
    }

    #if (BREAKDOWN_EXP)
        auto end_get_slab = std::chrono::high_resolution_clock::now();
        auto duration_get_slab = std::chrono::duration_cast<std::chrono::nanoseconds>(end_get_slab - start_get_slab);
        breakdown.get_slab += duration_get_slab.count();
    #endif

    auto current_size_class = slab_remote->get_size_class();

    // Allocate a new object in threadlocal cache
    void *local_obj_addr = nullptr;
    uint32_t local_object_lkey = 0;
    while (!local_obj_addr) {
        mm::breakdown_memory_alloc alloc_breakdown;
        memset(&alloc_breakdown, 0, sizeof(mm::breakdown_memory_alloc));
        auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_, &alloc_breakdown);
        local_obj_addr = obj_.ptr;
        local_object_lkey = obj_.lkey;
        if (local_obj_addr == nullptr) {
            if (check_timeout(start, remote_dereference_timeout)) {
                DEBUG_PANIC("Dereference timeout");
                return;
            }
            #if (BREAKDOWN_EXP)
                auto alloc_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(alloc_breakdown.end_alloc- alloc_breakdown.start_alloc);
                breakdown.wait_memory_free += alloc_duration.count();
            #endif
        } else {
            #if (BREAKDOWN_EXP)
                auto alloc_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(alloc_breakdown.end_alloc - alloc_breakdown.start_alloc);
                breakdown.slab_allocation += alloc_duration.count() - alloc_breakdown.wait_time;
                breakdown.wait_memory_free += alloc_breakdown.wait_time;
            #endif
            break;
        }
    }
    // ==================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
        auto cur = std::chrono::high_resolution_clock::now();
    #endif
    // ==================== Breakdown ==========================

    // Start transferring object
    int remote_node_id = slab_remote->get_node_id();
    auto rc = net::tl_net_res->rcs[remote_node_id];
    // Send rdma_read request to remote node
    ibv_qp *qp = rc->get_qp();
    ibv_sge sge;
    memset(&sge, 0, sizeof(sge));
    sge.addr = (uintptr_t)local_obj_addr;
    sge.length = mm::size_map.class_to_size(size_class_);
    sge.lkey = local_object_lkey;

    ibv_send_wr wr;
    memset(&wr, 0, sizeof(wr));
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.opcode = IBV_WR_RDMA_READ;
    wr.send_flags = IBV_SEND_SIGNALED;
    wr.wr.rdma.remote_addr = (uint64_t)slab_remote->get_start_addr() + offset * mm::size_map.class_to_size(size_class_);
    wr.wr.rdma.rkey = slab_remote->rkey;
    ibv_send_wr *bad_wr = nullptr;
    if (ibv_post_send(qp, &wr, &bad_wr)) {
        DEBUG_PANIC("Failed to post send request");
    }

    // Poll send cq for completion
    ibv_wc wc;
    int poll_result;
    do {
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc);
    } while (poll_result == 0);
    if (poll_result < 0) {
        DEBUG_PANIC("Failed to poll send cq");
    }
    if (wc.status != IBV_WC_SUCCESS) {
        common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wc.status));
        exit(1);
    }

    auto rma_read_content = *(uint64_t *)local_obj_addr;
    auto remote_addr__ = (uint64_t)slab_remote->get_start_addr() + offset * mm::size_map.class_to_size(size_class_);
    // if(slab_remote->test_slot(offset) == 0) {
    //     common::error("Slab Status %d", slab_remote->get_stat());
    //     common::error("Slab ID %lu", remote_slab_id);
    //     common::error("Size class: %d", this->get_size_class());
    // }
    if (rma_read_content != (uint64_t)this) {
        common::error("Failed to read object, content: %lx, this: %lx", rma_read_content, (uint64_t)this);
        common::error("Size class: %d", this->get_size_class());
        RemotablePointer *rp_read_from = reinterpret_cast<RemotablePointer*>(rma_read_content);
        if (rp_read_from == nullptr) {
            // Print Read Addr
            common::error("Read 0 from %lx, Slab ID: %lu", remote_addr__, remote_slab_id);
        }
        auto slab_id_this = RemotablePointer::get_slab_id(this->load_pointer());
        if (slab_id_this != remote_slab_id) {
            common::error("Two slab id not match %lu, %lu", remote_slab_id, slab_id_this);
        }
        common::error("Read from %lx, Slab ID: %lu", remote_addr__, remote_slab_id);
        auto read_pointer_content = rp_read_from->load_pointer();
        common::error("Read: %p, this: %p", read_pointer_content, this->load_pointer());
        auto slab_id_read = RemotablePointer::get_slab_id(read_pointer_content);
        common::error("Read slab id: %lu, this slab id: %lu", slab_id_read, slab_id_this);
        // Get slab from slabid_to_slab_map
        auto slab_read = mm::find_slab(slab_id_read);
        auto slab_this = mm::find_slab(slab_id_this);
        if (slab_read == slab_this) {
            common::error("Read slab and this slab are the same");
        } else {
            common::error("Read slab: %p, this slab: %p", slab_read, slab_this);
            common::error("Remote slab: %p", slab_remote);
            common::error("Read Slab -> slab_id: %p, this slab -> slab_id: %p", slab_read->get_slab_id(), slab_this->get_slab_id());
            common::error("Read slab start addr: %p, this slab start addr: %p",
                slab_read->get_start_addr(), slab_this->get_start_addr());
        }
        DEBUG_PANIC("Failed to read object");
    }

    // ============================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur2 = std::chrono::high_resolution_clock::now();
    auto duration_transfer = std::chrono::duration_cast<std::chrono::nanoseconds>(cur2 - cur);
    breakdown.slab_transfer += duration_transfer.count();
    #endif
    // ============================== Breakdown ==========================

    // Set new pointer
    #if (DEBUG_OBJ_METADATA)
        pthread_spin_lock(&remote_reverse_pointer_map_lock);
        auto key = (remote_slab_id << 13) | offset;
        remote_reverse_pointer_map.erase(key);
        pthread_spin_unlock(&remote_reverse_pointer_map_lock);
    #endif
    auto new_pointer_content = reinterpret_cast<uint64_t>(local_obj_addr) & address_mask;
    new_pointer_content |= present_mask;
    auto cur_ptr = pointer_.load();
    if (cur_ptr & present_mask) {
        DEBUG_PANIC("Pointer should not be present now");
    }
    auto res = cas_pointer(cur_ptr, new_pointer_content);
    if (!res) {
        common::error("Failed to set pointer content, cur: %lx, new: %lx", cur_ptr, new_pointer_content);
        DEBUG_PANIC("Failed to set pointer content");
    }
    #if (DEBUG_OBJ_METADATA)
        pthread_spin_lock(&reverse_pointer_map_lock);
        reverse_pointer_map[local_obj_addr] = this;
        pthread_spin_unlock(&reverse_pointer_map_lock);
    #endif

    // ===================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur3 = std::chrono::high_resolution_clock::now();
    auto duration_set_pointer = std::chrono::duration_cast<std::chrono::nanoseconds>(cur3 - cur2);
    breakdown.pointer_set_local += duration_set_pointer.count();
    #endif
    // ===================== Breakdown ==========================

    // Set bitmap in slab metadata
    slab_remote->clear_slot(offset);

    // If slab empty, release remote slab
    if (set_hole_on_swapping) {
        if (slab_remote->is_empty()) {
            // auto __slab = mm::find_slab_and_remove(remote_slab_id);
            // DEBUG_ASSERT(__slab == slab_remote, "Slab should be the same");
            auto stripe = reinterpret_cast<ec::SlabStripe*>(slab_remote->get_stripe());
            // Set Stripe Hole
            if (stripe) {
                stripe->set_stripe_holes(remote_node_id);
            }
            // DEBUG_ASSERT(stripe, "Stripe should not be null");
            if (RELEASE_SLAB_ON_SWAPPING){
                // Release the slab to page heaps
                if (if_release_stripe) {
                    for (int i = 0; i < ec::ec_m; i ++) {
                        auto rep_slab = stripe->get_slab(i);
                        mm::r_pageheaps[rep_slab->get_node_id()]->release_slab(rep_slab);
                    }
                } else {
                    mm::r_pageheaps[remote_node_id]->release_slab(slab_remote);
                }
            }
        }
    }
    // ===================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur4 = std::chrono::high_resolution_clock::now();
    auto duration_release = std::chrono::duration_cast<std::chrono::nanoseconds>(cur4 - cur3);
    breakdown.release_resource += duration_release.count();
    #endif
    // ===================== Breakdown ==========================

    #if (BREAKDOWN_EXP)
        swap_in_slab_record(remote_slab_id, current_size_class);
        swap_in_object_record(remote_slab_id);
    #endif
}

void RemotablePointer::fetch_remote_object_cross_coding_degraded(uint64_t remote_slab_id, uint32_t offset,
    std::chrono::high_resolution_clock::time_point start,
#if (BREAKDOWN_EXP)
    uint32_t remote_dereference_timeout, int failure_node_id, RemoteDereferenceBreakDown &breakdown) {
#else
    uint32_t remote_dereference_timeout, int failure_node_id) {
#endif
    auto object_size_ = mm::size_map.class_to_size(size_class_);
    #if (BREAKDOWN_EXP)
        auto start_get_slab = std::chrono::high_resolution_clock::now();
    #endif
    // Get slab metadata from slabid_to_slab_map
    auto slab_remote = mm::find_slab(remote_slab_id);
    if (slab_remote == nullptr) {
        DEBUG_PANIC("Failed to find slab in slabid_to_slab_map");
    }

    // Wait slab status to be REMOTE
    while(true) {
        auto s = slab_remote->get_stat();
        if (s == mm::SlabStatus::REMOTE) {
            break;
        }

        if (check_timeout(start, remote_dereference_timeout)) {
            common::info("Remote Dereference timeout, slab id: %lu", remote_slab_id);
            DEBUG_PANIC("Remote Dereference timeout");
            return;
        }
    }
    auto current_size_class = slab_remote->get_size_class();
    #if (BREAKDOWN_EXP)
        auto end_get_slab = std::chrono::high_resolution_clock::now();
        auto duration_get_slab = std::chrono::duration_cast<std::chrono::nanoseconds>(end_get_slab - start_get_slab);
        breakdown.get_slab += duration_get_slab.count();
    #endif

    // Allocate a new object in threadlocal cache
    void *local_obj_addr = nullptr;
    uint32_t local_object_lkey = 0;
    while (!local_obj_addr) {
        mm::breakdown_memory_alloc alloc_breakdown;
        memset(&alloc_breakdown, 0, sizeof(mm::breakdown_memory_alloc));
        auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_, &alloc_breakdown);
        local_obj_addr = obj_.ptr;
        local_object_lkey = obj_.lkey;
        if (local_obj_addr == nullptr) {
            if (check_timeout(start, remote_dereference_timeout)) {
                DEBUG_PANIC("Dereference timeout");
                return;
            }
            #if (BREAKDOWN_EXP)
                auto alloc_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(alloc_breakdown.end_alloc- alloc_breakdown.start_alloc);
                breakdown.wait_memory_free += alloc_duration.count();
            #endif
        } else {
            #if (BREAKDOWN_EXP)
                auto alloc_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(alloc_breakdown.end_alloc - alloc_breakdown.start_alloc);
                breakdown.slab_allocation += alloc_duration.count() - alloc_breakdown.wait_time;
                breakdown.wait_memory_free += alloc_breakdown.wait_time;
            #endif
            break;
        }
    }

    #if (BREAKDOWN_EXP)
        auto start_transfer= std::chrono::high_resolution_clock::now();
    #endif
    int remote_node_id = slab_remote->get_node_id();
    if (remote_node_id != failure_node_id) {
        // Start transferring object
        auto rc = net::tl_net_res->rcs[remote_node_id];
        // Send rdma_read request to remote node
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)local_obj_addr;
        sge.length = mm::size_map.class_to_size(size_class_);
        sge.lkey = local_object_lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_READ;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)slab_remote->get_start_addr() + offset * mm::size_map.class_to_size(size_class_);
        wr.wr.rdma.rkey = slab_remote->rkey;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }

        // Poll send cq for completion
        ibv_wc wc;
        int poll_result;
        do {
            poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc);
        } while (poll_result == 0);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
        }
        if (wc.status != IBV_WC_SUCCESS) {
            common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wc.status));
            exit(1);
        }
        #if (BREAKDOWN_EXP)
            breakdown.slab_transfer += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::high_resolution_clock::now() - start_transfer).count();
        #endif
    } else {
        auto stripe = (ec::SlabStripe *)slab_remote->get_stripe();
        if (stripe == nullptr) {
            common::error("Failed to find stripe in slab");
            DEBUG_PANIC("Failed to find stripe in slab");
            return;
        }
        uint64_t local_buffer_addr[ec::ec_k];
        uint32_t local_buffer_lkeys[ec::ec_k];
        uint64_t remote_objects[ec::ec_k];
        uint32_t remote_rkeys[ec::ec_k];
        uint32_t remote_nodes_id[ec::ec_k];
        for (int i = 0; i < ec::ec_k; i++) {
            if (i == failure_node_id) {
                local_buffer_addr[i] = (uint64_t)local_obj_addr;
                local_buffer_lkeys[i] = local_object_lkey;
                remote_objects[i] = (uint64_t)slab_remote->get_start_addr() + offset * object_size_;
                remote_rkeys[i] = slab_remote->rkey;
                remote_nodes_id[i] = i; // The failed node
            } else {
                local_buffer_addr[i] = (uint64_t)tmp_buffer[i].ptr;
                local_buffer_lkeys[i] = tmp_buffer[i].lkey;
                auto slab_start_addr = stripe->get_slab(i)->get_start_addr();
                // Same offset for all slabs
                remote_objects[i] = (uint64_t)slab_start_addr + offset * object_size_;
                remote_rkeys[i] = stripe->get_slab(i)->rkey;
                remote_nodes_id[i] = stripe->get_slab(i)->get_node_id();
            }
        }

        for (int i = 0; i < ec::ec_k; i++) {
            auto rc = net::tl_net_res->rcs[remote_nodes_id[i]];
            ibv_qp *qp = rc->get_qp();
            ibv_sge sge;
            memset(&sge, 0, sizeof(sge));
            sge.addr = local_buffer_addr[i];
            sge.length = object_size_;
            sge.lkey = local_buffer_lkeys[i];

            ibv_send_wr wr;
            memset(&wr, 0, sizeof(wr));
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.opcode = IBV_WR_RDMA_READ;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = remote_objects[i];
            wr.wr.rdma.rkey = remote_rkeys[i];
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                DEBUG_PANIC("Failed to post send request");
                return;
            }
        }

        // Poll send cq for completion
        ibv_wc wcs[ec::ec_k];
        memset(wcs, 0, sizeof(wcs));
        int poll_result = 0;
        int complete_num = 0;
        while (complete_num < ec::ec_k) {
            memset(wcs, 0, sizeof(wcs));
            poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
            if (poll_result < 0) {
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
        }
        #if (BREAKDOWN_EXP)
            auto end_transfer = std::chrono::high_resolution_clock::now();
            breakdown.slab_transfer += std::chrono::duration_cast<std::chrono::nanoseconds>(end_transfer - start_transfer).count();
        #endif
        // Do EC
        u_char *recov[ec::ec_k];
        u_char *corrupted[1];
        corrupted[0] = (u_char *)tmp_buffer[failure_node_id].ptr;
        for (int i = 0; i < ec::ec_k; i++) {
            recov[i] = (u_char *)local_buffer_addr[i];
        }
        ec_encode_data(object_size_, ec::ec_k, 1, ec::g_de_tbls, recov, corrupted);
        uint64_t rma_read_content = *(uint64_t *)local_obj_addr;
        if (rma_read_content != (uint64_t)this) {
            common::error("Failed to read object, content: %lx, this: %lx", rma_read_content, (uint64_t)this);
            // for (int i = 0; i < ec::ec_k; i++) {
            //     common::error("Write to %lx, read to %lx", stripe->debug_get_rma_write_remote_object_addr(i), remote_objects[i]);
            // }
            DEBUG_PANIC("Failed to read object");
        }
        #if (BREAKDOWN_EXP)
            auto end_ec = std::chrono::high_resolution_clock::now();
            breakdown.do_ec += std::chrono::duration_cast<std::chrono::nanoseconds>(end_ec - end_transfer).count();
        #endif
    }

    #if (BREAKDOWN_EXP)
        auto start_pointer_set = std::chrono::high_resolution_clock::now();
    #endif
    // Set new pointer
    #if (DEBUG_OBJ_METADATA)
        pthread_spin_lock(&remote_reverse_pointer_map_lock);
        auto key = (remote_slab_id << 13) | offset;
        remote_reverse_pointer_map.erase(key);
        pthread_spin_unlock(&remote_reverse_pointer_map_lock);
    #endif
    auto new_pointer_content = reinterpret_cast<uint64_t>(local_obj_addr) & address_mask;
    new_pointer_content |= present_mask;
    auto cur_ptr = pointer_.load();
    if (cur_ptr & present_mask) {
        DEBUG_PANIC("Pointer should not be present now");
    }
    auto res = cas_pointer(cur_ptr, new_pointer_content);
    if (!res) {
        common::error("Failed to set pointer content, cur: %lx, new: %lx", cur_ptr, new_pointer_content);
        DEBUG_PANIC("Failed to set pointer content");
    }
    #if (DEBUG_OBJ_METADATA)
        pthread_spin_lock(&reverse_pointer_map_lock);
        reverse_pointer_map[local_obj_addr] = this;
        pthread_spin_unlock(&reverse_pointer_map_lock);
    #endif

    // ===================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
        auto cur3 = std::chrono::high_resolution_clock::now();
        auto duration_set_pointer = std::chrono::duration_cast<std::chrono::nanoseconds>(cur3 - start_pointer_set);
        breakdown.pointer_set_local += duration_set_pointer.count();
    #endif
    // ===================== Breakdown ==========================

    // Set bitmap in slab metadata
    slab_remote->clear_slot(offset);

    // If slab empty, release remote slab
    if (slab_remote->is_empty()) {
        // auto __slab = mm::find_slab_and_remove(remote_slab_id);
        // DEBUG_ASSERT(__slab == slab_remote, "Slab should be the same");
        if (RELEASE_SLAB_ON_SWAPPING) {
            // Release the slab to page heaps
            mm::r_pageheaps[remote_node_id]->release_slab(slab_remote);
        } else {
            // Set Stripe Hole
            auto stripe = reinterpret_cast<ec::SlabStripe*>(slab_remote->get_stripe());
            if (stripe) {
                DEBUG_ASSERT(stripe, "Stripe should not be null");
                stripe->set_stripe_holes(slab_remote->get_node_id());
            }
        }
    }
    // ===================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur4 = std::chrono::high_resolution_clock::now();
    auto duration_release = std::chrono::duration_cast<std::chrono::nanoseconds>(cur4 - cur3);
    breakdown.release_resource += duration_release.count();
    #endif
    // ===================== Breakdown ==========================

    #if (BREAKDOWN_EXP)
        swap_in_slab_record(remote_slab_id, current_size_class);
        swap_in_object_record(remote_slab_id);
    #endif
}

void RemotablePointer::fetch_remote_slab_degraded(uint64_t remote_slab_id,
    std::chrono::high_resolution_clock::time_point start,
    uint32_t remote_dereference_timeout, bool is_degraded, int failure_node_id) {

    auto cur = start;
    // Get slab metadata from slabid_to_slab_map
    auto slab_remote = mm::find_slab_and_remove(remote_slab_id);
    if (slab_remote == nullptr) {
        // Used for debugging
        // DEBUG_PANIC("Failed to find slab in slabid_to_slab_map");
        // If slab transfering or free, wait until P bit is set
        while (true) {
            auto _rp = pointer_.load();
            if (_rp & present_mask) {
                break;
            }
            if (check_timeout(start, remote_dereference_timeout)) {
                common::info("Remote Dereference timeout, slab id: %lu", remote_slab_id);
                DEBUG_PANIC("Remote Dereference timeout");
                return;
            }
        }
        return;
    }

    // Wait slab status to be REMOTE
    while (true) {
        auto s = slab_remote->get_stat();
        if (s == mm::SlabStatus::REMOTE) {
            break;
        }
        if (s == mm::SlabStatus::TRANSFERRING) {
            // If slab is transferring, wait until P bit is set
            // print current slab id
            common::info("Slab %lu is transferring", remote_slab_id);
            DEBUG_PANIC("Should not be transferring");
        }
        if (check_timeout(start, remote_dereference_timeout)) {
            common::info("Remote Dereference timeout, slab id: %lu", remote_slab_id);
            DEBUG_PANIC("Remote Dereference timeout");
            return;
        }
    }

    // If not, start transferring slab
    int expected = 0;
    auto cas_res = slab_remote->remote_access_count.compare_exchange_strong(expected, 1);
    if (!cas_res) {
        common::error("Remote access count should be 0, remote access count: %d", slab_remote->remote_access_count.load());
        DEBUG_PANIC("Remote access count should be 0");
        exit(1);
    }

    slab_remote->set_stat(mm::SlabStatus::TRANSFERRING);
    // Allocate a new slab in local
    mm::Slab *new_slab;
    while (true) {
        new_slab = mm::l_thread_slab_cache->allocate_slab(slab_remote->get_size_class());
        if (new_slab != nullptr) {
            break;
        }
        if (check_timeout(start, remote_dereference_timeout)) {
            common::error("Allocate slab too long in remote dereference, page num: %d", slab_remote->get_num_pages());
            mm::l_pageheap->print_pageheap_slab_num();
            DEBUG_PANIC("Allocate slab too long in remote dereference");
            exit(1);
        }
    }

    int remote_node_id = slab_remote->get_node_id();
    void *new_slab_addr = new_slab->get_start_addr();
    if (remote_node_id != failure_node_id) {
        // Swap in the slab
        auto rc = net::tl_net_res->rcs[remote_node_id];
        // Send rdma_read request to remote node
        ibv_qp *qp = rc->get_qp();
        DEBUG_ASSERT(qp, "QP is nullptr");
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)new_slab_addr;
        sge.length = slab_remote->get_num_pages() * mm::page_size_;
        sge.lkey = new_slab->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.wr_id = net::tl_net_res->next_wr_id++;
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_READ;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)slab_remote->get_start_addr();
        wr.wr.rdma.rkey = slab_remote->rkey;

        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }

        // Poll send cq for completion
        ibv_wc wc;
        int poll_result;
        do {
            poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc);
        } while (poll_result == 0);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
        }
        if (wc.status != IBV_WC_SUCCESS) {
            common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wc.status));
            exit(1);
        }
        net::tl_net_res->wrid_to_rc.erase(wc.wr_id);
    } else {
        uint64_t local_buffer_addr[ec::ec_k];
        uint32_t local_buffer_lkeys[ec::ec_k];
        uint64_t remote_objects[ec::ec_k];
        uint32_t remote_rkeys[ec::ec_k];
        uint32_t remote_nodes_id[ec::ec_k];
        for (int i = 0; i < ec::ec_k; i++) {
            if (i == failure_node_id) {
                local_buffer_addr[i] = (uint64_t)new_slab_addr;
                local_buffer_lkeys[i] = new_slab->lkey;
                remote_objects[i] = (uint64_t)slab_remote->get_start_addr();
                remote_rkeys[i] = slab_remote->rkey;
                remote_nodes_id[i] = i; // The failed node
            } else {
                local_buffer_addr[i] = (uint64_t)tmp_buffer[i].ptr;
                local_buffer_lkeys[i] = tmp_buffer[i].lkey;
                remote_objects[i] = (uint64_t)slab_remote->get_start_addr();
                remote_rkeys[i] = slab_remote->rkey;
                remote_nodes_id[i] = failure_node_id;
            }
        }

        for (int i = 0; i < ec::ec_k; i++) {
            auto rc = net::tl_net_res->rcs[remote_nodes_id[i]];
            ibv_qp *qp = rc->get_qp();
            ibv_sge sge;
            memset(&sge, 0, sizeof(sge));
            sge.addr = local_buffer_addr[i];
            sge.length = new_slab->get_num_pages() * mm::page_size_;
            sge.lkey = local_buffer_lkeys[i];

            ibv_send_wr wr;
            memset(&wr, 0, sizeof(wr));
            wr.sg_list = &sge;
            wr.num_sge = 1;
            wr.opcode = IBV_WR_RDMA_READ;
            wr.send_flags = IBV_SEND_SIGNALED;
            wr.wr.rdma.remote_addr = remote_objects[i];
            wr.wr.rdma.rkey = remote_rkeys[i];
            ibv_send_wr *bad_wr = nullptr;
            if (ibv_post_send(qp, &wr, &bad_wr)) {
                DEBUG_PANIC("Failed to post send request");
                return;
            }
        }

        // Poll send cq for completion
        ibv_wc wcs[ec::ec_k];
        memset(wcs, 0, sizeof(wcs));
        int poll_result = 0;
        int complete_num = 0;
        while (complete_num < ec::ec_k) {
            memset(wcs, 0, sizeof(wcs));
            poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_k, wcs);
            if (poll_result < 0) {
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
        }
        // Do EC
        u_char *recov[ec::ec_k];
        u_char *corrupted[1];
        corrupted[0] = (u_char *)tmp_buffer[failure_node_id].ptr;
        for (int i = 0; i < ec::ec_k; i++) {
            recov[i] = (u_char *)local_buffer_addr[i];
        }
        ec_encode_data(new_slab->get_num_pages() * mm::page_size_, ec::ec_k, 1, ec::g_de_tbls, recov, corrupted);
    }

    DEBUG_ASSERT(slab_remote, "Slab is nullptr");
    DEBUG_ASSERT((pointer_.load() & present_mask) == 0, "Pointer should not be present now");
    // Set all remotablepointer in the slab to local
    auto size_class = slab_remote->get_size_class();
    auto object_num_on_slab = mm::size_map.get_object_num_per_slab(size_class);
    for (int i = 0; i < object_num_on_slab; i++) {
        if (slab_remote->test_slot(i) == 0) {
            // If the slot is not used, continue
            DEBUG_ASSERT(!new_slab->test_slot(i), "Slot should not be marked");
            new_slab->clear_slot(i);
            continue;
        }
        // Get RemotablePointer * from remote_reverse_pointer_map
        // Try get from object first 8byte
        auto obj_addr = reinterpret_cast<uint64_t>(new_slab_addr) + i * mm::size_map.class_to_size(size_class);
        auto obj_content = *(uint64_t *)obj_addr;
        auto rp_from_objmeta = reinterpret_cast<RemotablePointer *>(obj_content);
        auto rp = rp_from_objmeta;
        #if (BREAKDOW_POINTER_SET)
            auto pointer_set_cur2 = std::chrono::high_resolution_clock::now();
            bps.get_remotable_pointer += std::chrono::duration_cast<std::chrono::nanoseconds>(pointer_set_cur2 - pointer_set_cur1).count();
        #endif
        // Set new pointer
        auto obj_new_addr = reinterpret_cast<uint64_t>(new_slab_addr) + i * mm::size_map.class_to_size(size_class);
        DEBUG_ASSERT(*(uint64_t *)obj_new_addr == (uint64_t)rp, "RemotablePointer address inconsistent after RDMA read");
        auto new_pointer_content = obj_new_addr & address_mask;
        new_pointer_content |= present_mask;
        auto cur = rp->pointer_.load();
        if (cur & present_mask) {
            DEBUG_PANIC("Pointer should not be present now");
        }
        auto res = rp->cas_pointer(cur, new_pointer_content);
        if (!res) {
            common::error("Failed to set pointer content, cur: %lx, new: %lx", cur, new_pointer_content);
            DEBUG_PANIC("Failed to set pointer content");
        }

        // Set bitmap in slab metadata
        new_slab->mark_slot(i);
    }

    auto slab_size_class = slab_remote->get_size_class();
    // Add slab back to global slab list
    mm::global_slab_cache.push_back_small_object_slab(slab_size_class, new_slab);

    if (RELEASE_SLAB_ON_SWAPPING) {
        // release remote slab
        mm::r_pageheaps[remote_node_id]->release_slab(slab_remote);
    } else {
        // Set Stripe Hole
        auto stripe = reinterpret_cast<ec::SlabStripe*>(slab_remote->get_stripe());
        stripe->set_stripe_holes(slab_remote->get_node_id());
    }
}


// Access remote object by fetching whole slab
#if (BREAKDOWN_EXP)
void RemotablePointer::fetch_remote_slab(uint64_t remote_slab_id,
                       std::chrono::high_resolution_clock::time_point start,
                       uint32_t remote_dereference_timeout, RemoteDereferenceBreakDown &breakdown) {
#else
void RemotablePointer::fetch_remote_slab(uint64_t remote_slab_id,
                       std::chrono::high_resolution_clock::time_point start,
                       uint32_t remote_dereference_timeout) {
#endif
    auto cur = start;
    // Get slab metadata from slabid_to_slab_map
    #if (BREAKDOWN_EXP)
        auto start_get_slab = std::chrono::high_resolution_clock::now();
    #endif
    auto slab_remote = mm::find_slab_and_remove(remote_slab_id);
    if (slab_remote == nullptr) {
        // Used for debugging
        // DEBUG_PANIC("Failed to find slab in slabid_to_slab_map");
        // If slab transfering or free, wait until P bit is set
        while (true) {
            auto _rp = pointer_.load();
            if (_rp & present_mask) {
                break;
            }
            if (check_timeout(start, remote_dereference_timeout)) {
                common::info("Remote Dereference timeout, slab id: %lu", remote_slab_id);
                DEBUG_PANIC("Remote Dereference timeout");
                return;
            }
        }
        return;
    }
    #if (BREAKDOWN_EXP)
        auto end_get_slab = std::chrono::high_resolution_clock::now();
        auto duration_get_slab = std::chrono::duration_cast<std::chrono::nanoseconds>(end_get_slab - start_get_slab);
        breakdown.get_slab += duration_get_slab.count();
    #endif

    // Wait slab status to be REMOTE
    while (true) {
        auto s = slab_remote->get_stat();
        if (s == mm::SlabStatus::REMOTE) {
            break;
        }
        if (s == mm::SlabStatus::TRANSFERRING) {
            // If slab is transferring, wait until P bit is set
            // print current slab id
            common::info("Slab %lu is transferring", remote_slab_id);
            DEBUG_PANIC("Should not be transferring");
        }
        if (check_timeout(start, remote_dereference_timeout)) {
            common::info("Remote Dereference timeout, slab id: %lu", remote_slab_id);
            DEBUG_PANIC("Remote Dereference timeout");
            return;
        }
    }

    // If not, start transferring slab
    int expected = 0;
    auto cas_res = slab_remote->remote_access_count.compare_exchange_strong(expected, 1);
    if (!cas_res) {
        common::error("Remote access count should be 0, remote access count: %d", slab_remote->remote_access_count.load());
        DEBUG_PANIC("Remote access count should be 0");
        exit(1);
    }

    slab_remote->set_stat(mm::SlabStatus::TRANSFERRING);
    // Allocate a new slab in local
    mm::Slab *new_slab;
    while (true) {
        #if (BREAKDOWN_EXP)
            mm::breakdown_memory_alloc alloc_breakdown;
            memset(&alloc_breakdown, 0, sizeof(alloc_breakdown));
            new_slab = mm::l_thread_slab_cache->allocate_slab(slab_remote->get_size_class(), &alloc_breakdown);
        #else
            new_slab = mm::l_thread_slab_cache->allocate_slab(slab_remote->get_size_class());
        #endif
        // new_slab = mm::l_pageheap->allocate_slab(slab_remote->get_num_pages());
        if (new_slab != nullptr) {
            //=============================== Breakdown ==========================
            #if (BREAKDOWN_EXP)
                auto _time = std::chrono::duration_cast<std::chrono::nanoseconds>(alloc_breakdown.end_alloc - alloc_breakdown.start_alloc);
                auto wait_time = alloc_breakdown.wait_time;
                auto slab_allocation_time = _time.count() - wait_time;
                breakdown.slab_allocation += slab_allocation_time;
                breakdown.wait_memory_free += wait_time;
            #endif
            // ============================== Breakdown ==========================
            break;
        }
        // DEBUG_PANIC("Allocate slab failed in remote dereference");
        #if (BREAKDOWN_EXP)
            auto _time = std::chrono::duration_cast<std::chrono::nanoseconds>(alloc_breakdown.end_alloc - alloc_breakdown.start_alloc);
            breakdown.wait_memory_free += _time.count();
        #endif
        if (check_timeout(start, remote_dereference_timeout)) {
            common::error("Allocate slab too long in remote dereference, page num: %d", slab_remote->get_num_pages());
            mm::l_pageheap->print_pageheap_slab_num();
            DEBUG_PANIC("Allocate slab too long in remote dereference");
            exit(1);
        }
    }
    auto end_allocation_time = std::chrono::high_resolution_clock::now();
    swap_in_amount += slab_remote->get_num_pages() * mm::page_size_;

    // new_slab->set_size_class(slab_remote->get_size_class());
    void *new_slab_addr = new_slab->get_start_addr();
    // Swap in the slab
    int remote_node_id = slab_remote->get_node_id();
    auto rc = net::tl_net_res->rcs[remote_node_id];
    // Send rdma_read request to remote node
    ibv_qp *qp = rc->get_qp();
    DEBUG_ASSERT(qp, "QP is nullptr");
    ibv_sge sge;
    memset(&sge, 0, sizeof(sge));
    sge.addr = (uintptr_t)new_slab_addr;
    sge.length = slab_remote->get_num_pages() * mm::page_size_;
    sge.lkey = new_slab->lkey;

    ibv_send_wr wr;
    memset(&wr, 0, sizeof(wr));
    wr.wr_id = net::tl_net_res->next_wr_id++;
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.opcode = IBV_WR_RDMA_READ;
    wr.send_flags = IBV_SEND_SIGNALED;
    wr.wr.rdma.remote_addr = (uint64_t)slab_remote->get_start_addr();
    wr.wr.rdma.rkey = slab_remote->rkey;

    ibv_send_wr *bad_wr = nullptr;
    if (ibv_post_send(qp, &wr, &bad_wr)) {
        DEBUG_PANIC("Failed to post send request");
    }

    // Poll send cq for completion
    ibv_wc wc;
    int poll_result;
    do {
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc);
    } while (poll_result == 0);
    if (poll_result < 0) {
        DEBUG_PANIC("Failed to poll send cq");
    }
    if (wc.status != IBV_WC_SUCCESS) {
        common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wc.status));
        exit(1);
    }
    net::tl_net_res->wrid_to_rc.erase(wc.wr_id);

    // ============================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur2 = std::chrono::high_resolution_clock::now();
    auto duration_transfer = std::chrono::duration_cast<std::chrono::nanoseconds>(cur2 - end_allocation_time);
    breakdown.slab_transfer += duration_transfer.count();
    #endif
    // ============================== Breakdown ==========================

    #if (BREAKDOWN_EXP)
        swap_in_slab_record(remote_slab_id, slab_remote->get_size_class());
    #endif

    DEBUG_ASSERT(slab_remote, "Slab is nullptr");
    DEBUG_ASSERT((pointer_.load() & present_mask) == 0, "Pointer should not be present now");
    // Set all remotablepointer in the slab to local
    auto size_class = slab_remote->get_size_class();
    auto object_num_on_slab = mm::size_map.get_object_num_per_slab(size_class);
    #if (BREAKDOW_POINTER_SET)
        struct breakdown_pointer_set bps = {0, 0, 0, 0};
    #endif
    for (int i = 0; i < object_num_on_slab; i++) {
        #if (BREAKDOW_POINTER_SET)
            auto pointer_set_cur1 = std::chrono::high_resolution_clock::now();
        #endif
        if (slab_remote->test_slot(i) == 0) {
            // If the slot is not used, continue
            DEBUG_ASSERT(!new_slab->test_slot(i), "Slot should not be marked");
            new_slab->clear_slot(i);
            continue;
        }
        // Get RemotablePointer * from remote_reverse_pointer_map
        // Try get from object first 8byte
        auto obj_addr = reinterpret_cast<uint64_t>(new_slab_addr) + i * mm::size_map.class_to_size(size_class);
        auto obj_content = *(uint64_t *)obj_addr;
        auto rp_from_objmeta = reinterpret_cast<RemotablePointer *>(obj_content);

        // Used for debugging obj metadata
        #if (DEBUG_OBJ_METADATA)
            // auto key = (remote_slab_id << 13) | i;
            // pthread_spin_lock(&remote_reverse_pointer_map_lock);
            // auto it = remote_reverse_pointer_map.find(key);
            // if (it == remote_reverse_pointer_map.end()) {
            //     // DEBUG_ASSERT(!find_res, "Cannot find RemotablePointer in remote_reverse_pointer_map, but found in concurrent map");
            //     DEBUG_ASSERT(slab_m->test_slot(i) == 0, "Cannot find RemotablePointer in remote_reverse_pointer_map for a used slot");
            //     pthread_spin_unlock(&remote_reverse_pointer_map_lock);
            //     // Set bitmap in slab metadata
            //     DEBUG_ASSERT(!new_slab->test_slot(i), "Slot should not be marked");
            //     new_slab->clear_slot(i);
            //     DEBUG_ASSERT(rp_from_objmeta == nullptr, "RemotablePointer should be nullptr");
            //     continue;
            // }
            // auto rp_from_map = it->second;
            // remote_reverse_pointer_map.erase(key);
            // pthread_spin_unlock(&remote_reverse_pointer_map_lock);
            // DEBUG_ASSERT(rp_from_objmeta == rp_from_map, "Two RemotablePointer should be the same");
        #endif
        auto rp = rp_from_objmeta;
        #if (BREAKDOW_POINTER_SET)
            auto pointer_set_cur2 = std::chrono::high_resolution_clock::now();
            bps.get_remotable_pointer += std::chrono::duration_cast<std::chrono::nanoseconds>(pointer_set_cur2 - pointer_set_cur1).count();
        #endif
        #if (BREAKDOWN_EXP)
            rp->swap_in_object_record(remote_slab_id);
        #endif
        // Set new pointer
        auto obj_new_addr = reinterpret_cast<uint64_t>(new_slab_addr) + i * mm::size_map.class_to_size(size_class);
        DEBUG_ASSERT(*(uint64_t *)obj_new_addr == (uint64_t)rp, "RemotablePointer address inconsistent after RDMA read");
        auto new_pointer_content = obj_new_addr & address_mask;
        new_pointer_content |= present_mask;
        auto cur = rp->pointer_.load();
        if (cur & present_mask) {
            DEBUG_PANIC("Pointer should not be present now");
        }
        auto res = rp->cas_pointer(cur, new_pointer_content);
        if (!res) {
            common::error("Failed to set pointer content, cur: %lx, new: %lx", cur, new_pointer_content);
            DEBUG_PANIC("Failed to set pointer content");
        }

        #if (BREAKDOW_POINTER_SET)
            auto pointer_set_cur3 = std::chrono::high_resolution_clock::now();
            bps.cas_pointer += std::chrono::duration_cast<std::chrono::nanoseconds>(pointer_set_cur3 - pointer_set_cur2).count();
        #endif
        // Use store instead of cas
        // rp->pointer_.store(new_pointer_content);
        #if (DEBUG_OBJ_METADATA)
            pthread_spin_lock(&reverse_pointer_map_lock);
            reverse_pointer_map[reinterpret_cast<void*>(obj_new_addr)] = rp;
            pthread_spin_unlock(&reverse_pointer_map_lock);
        #endif

        #if (BREAKDOW_POINTER_SET)
            auto pointer_set_cur4 = std::chrono::high_resolution_clock::now();
            bps.set_reverse_pointer += std::chrono::duration_cast<std::chrono::nanoseconds>(pointer_set_cur4 - pointer_set_cur3).count();
        #endif

        // Set bitmap in slab metadata
        new_slab->mark_slot(i);

        #if (BREAKDOW_POINTER_SET)
            auto pointer_set_cur5 = std::chrono::high_resolution_clock::now();
            bps.mark_slot += std::chrono::duration_cast<std::chrono::nanoseconds>(pointer_set_cur5 - pointer_set_cur4).count();
        #endif
    }

    #if (BREAKDOW_POINTER_SET)
        pthread_spin_lock(&breakdown_pointer_set_spin_lock);
        breakdown_pointer_set_lats.push_back(bps);
        pthread_spin_unlock(&breakdown_pointer_set_spin_lock);
    #endif

    //=============================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur3 = std::chrono::high_resolution_clock::now();
    auto duration_pointer_set = std::chrono::duration_cast<std::chrono::nanoseconds>(cur3 - cur2);
    breakdown.pointer_set_local += duration_pointer_set.count();
    #endif
    // ============================== Breakdown ==========================

    auto slab_size_class = slab_remote->get_size_class();
    // Add slab back to global slab list
    mm::global_slab_cache.push_back_small_object_slab(slab_size_class, new_slab);

    //================================ Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur4 = std::chrono::high_resolution_clock::now();
    auto duration_put_back = std::chrono::duration_cast<std::chrono::nanoseconds>(cur4 - cur3);
    breakdown.put_slab_into_global_list += duration_put_back.count();
    #endif
    // ============================== Breakdown ==========================

    if (RELEASE_SLAB_ON_SWAPPING) {
        // release remote slab
        mm::r_pageheaps[remote_node_id]->release_slab(slab_remote);
    } else {
        // Set Stripe Hole
        auto stripe = reinterpret_cast<ec::SlabStripe*>(slab_remote->get_stripe());
        stripe->set_stripe_holes(slab_remote->get_node_id());
    }

    //================================ Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur5 = std::chrono::high_resolution_clock::now();
    auto duration_release = std::chrono::duration_cast<std::chrono::nanoseconds>(cur5 - cur4);
    breakdown.release_resource += duration_release.count();
    #endif
    // ============================== Breakdown ==========================

}

void* RemotablePointer::dereference(uint32_t object_allocation_timeout) {
    uint32_t local_dereference_timeout = 3000000;
    uint32_t remote_dereference_timeout = 10000000;
    uint32_t max_snapshot_size_class = mm::size_map.get_size_class(1 * KiB) - 1;
    // start time us
    auto start = std::chrono::high_resolution_clock::now();
    int try_count = 0;
#if (BREAKDOWN_EXP)
    RemoteDereferenceBreakDown breakdown;
    memset(&breakdown, 0, sizeof(RemoteDereferenceBreakDown));
    int if_remote_access = 0;
    auto function_start = start;
    if (UNLIKELY(breakdown_exp_stop__ == 1)) {
        while(1); // Wait for the end of the experiment
    }
#endif
    while (true) {
        try_count++;
        // Load Pointer
        uint64_t _rp = pointer_.load();

        // If P bit unset, fetch the whole slab
        // And try again
        if (!(_rp & present_mask)) {
            if (try_count != 1) {
                start = std::chrono::high_resolution_clock::now();
            }
            if (granularity_ == slab_granularity) {
                uint64_t slab_id = _rp & slab_id_mask;
                #if (BREAKDOWN_EXP)
                if (eval) {
                    if_remote_access = 1;
                }
                fetch_remote_slab(slab_id, start, remote_dereference_timeout, breakdown);
                #else
                if (is_degraded_read()) {
                    fetch_remote_slab_degraded(slab_id, start, remote_dereference_timeout, true, get_failure_node_id());
                } else {
                    fetch_remote_slab(slab_id, start, remote_dereference_timeout);
                }
                #endif
            } else {
                auto coding_method = mm::coding_method(size_class_);
                #if (BREAKDOWN_EXP)
                if (eval) {
                    if_remote_access = 1; // used for breakdown
                }
                if (coding_method == mm::CodingMethod::CROSS_CODING || coding_method == mm::CodingMethod::CROSS_CODING_ASYNC) {
                    while (true) {
                        if (pointer_exit_flag) {
                            common::info("Exit flag set, exit dereference");
                            return nullptr;
                        }
                        auto start_pointer_ctnt= _rp;
                        auto access_bit_ctnt = start_pointer_ctnt | access_mask;
                        auto cas_res = cas_pointer(start_pointer_ctnt, access_bit_ctnt);
                        if (cas_res) {
                            break;
                            _rp = access_bit_ctnt;
                        }
                    }
                    uint32_t offset = get_object_slot(_rp);
                    uint64_t slab_id = _rp & slab_id_mask;
                    if (is_degraded_read()) {
                        fetch_remote_object_cross_coding_degraded(slab_id, offset, start, remote_dereference_timeout, get_failure_node_id(), breakdown);
                    } else {
                        fetch_remote_object_cross_coding(slab_id, offset, start, remote_dereference_timeout, breakdown);
                    }
                } else if (coding_method == mm::CodingMethod::SELF_CODING) {
                    ec::stripe_id_t stripe_id = _rp & stripe_id_mask;
                    if (is_degraded_read()) {
                        fetch_remote_object_self_coding_degraded(stripe_id, start, remote_dereference_timeout, get_failure_node_id(), breakdown);
                    } else {
                        fetch_remote_object_self_coding(stripe_id, start, remote_dereference_timeout, breakdown);
                    }
                } else if (coding_method == mm::CodingMethod::SELF_CODING_ASYNC) {
                    // Set A bit
                    while (true) {
                        if (pointer_exit_flag) {
                            common::info("Exit flag set, exit dereference");
                            return nullptr;
                        }
                        auto start_pointer_ctnt= _rp;
                        auto access_bit_ctnt = start_pointer_ctnt | access_mask;
                        auto cas_res = cas_pointer(start_pointer_ctnt, access_bit_ctnt);
                        if (cas_res) {
                            break;
                            _rp = access_bit_ctnt;
                        }
                    }
                    ec::stripe_id_t stripe_id = _rp & stripe_id_mask;
                    int idx = get_object_slot(_rp);
                    if (is_degraded_read()) {
                        DEBUG_PANIC("Unimplemented degraded read for SELF_CODING_ASYNC");
                    } else {
                        fetch_remote_object_self_coding_with_slab_stripe(stripe_id, idx, start, remote_dereference_timeout, breakdown);
                    }
                }
                #else
                if (coding_method == mm::CodingMethod::CROSS_CODING || coding_method == mm::CodingMethod::NON_FT || coding_method == mm::CodingMethod::CROSS_CODING_ASYNC || coding_method == mm::CodingMethod::REP3) {
                    // Set A bit
                    while (true) {
                        if (pointer_exit_flag) {
                            common::info("Exit flag set, exit dereference");
                            return nullptr;
                        }
                        auto start_pointer_ctnt= _rp;
                        auto access_bit_ctnt = start_pointer_ctnt | access_mask;
                        auto cas_res = cas_pointer(start_pointer_ctnt, access_bit_ctnt);
                        if (cas_res) {
                            break;
                            _rp = access_bit_ctnt;
                        }
                    }
                    uint32_t offset = get_object_slot(_rp);
                    uint64_t slab_id = _rp & slab_id_mask;
                    if (is_degraded_read()) {
                        fetch_remote_object_cross_coding_degraded(slab_id, offset, start, remote_dereference_timeout, get_failure_node_id());
                    } else {
                        fetch_remote_object_cross_coding(slab_id, offset, start, remote_dereference_timeout);
                    }
                } else if (coding_method == mm::CodingMethod::SELF_CODING) {
                    // Set A bit
                    while (true) {
                        if (pointer_exit_flag) {
                            common::info("Exit flag set, exit dereference");
                            return nullptr;
                        }
                        auto start_pointer_ctnt= _rp;
                        auto access_bit_ctnt = start_pointer_ctnt | access_mask;
                        auto cas_res = cas_pointer(start_pointer_ctnt, access_bit_ctnt);
                        if (cas_res) {
                            break;
                            _rp = access_bit_ctnt;
                        }
                    }
                    ec::stripe_id_t stripe_id = _rp & stripe_id_mask;
                    if (is_degraded_read()) {
                        fetch_remote_object_self_coding_degraded(stripe_id, start, remote_dereference_timeout, get_failure_node_id());
                    } else {
                        fetch_remote_object_self_coding(stripe_id, start, remote_dereference_timeout);
                    }
                } else if (coding_method == mm::CodingMethod::SELF_CODING_ASYNC) {
                    // Set A bit
                    while (true) {
                        if (pointer_exit_flag) {
                            common::info("Exit flag set, exit dereference");
                            return nullptr;
                        }
                        auto start_pointer_ctnt= _rp;
                        auto access_bit_ctnt = start_pointer_ctnt | access_mask;
                        auto cas_res = cas_pointer(start_pointer_ctnt, access_bit_ctnt);
                        if (cas_res) {
                            break;
                            _rp = access_bit_ctnt;
                        }
                    }
                    ec::stripe_id_t stripe_id = _rp & stripe_id_mask;
                    int idx = get_object_slot(_rp);
                    if (is_degraded_read()) {
                        fetch_remote_object_self_coding_with_slab_stripe_degraded(stripe_id, idx, start, remote_dereference_timeout, get_failure_node_id());
                        // fetch_remote_object_self_coding_with_slab_stripe(stripe_id, idx, start, remote_dereference_timeout);
                    } else {
                        fetch_remote_object_self_coding_with_slab_stripe(stripe_id, idx, start, remote_dereference_timeout);
                    }
                } else {
                    DEBUG_PANIC("");
                }
                #endif
                swap_in_amount += mm::size_map.class_to_size(size_class_);
            }
            start = std::chrono::high_resolution_clock::now();
            continue;
        }

        // Check if M or E bit is set
        if (_rp & moving_mask || _rp & evicting_mask) {
            // If not small object, wait the object to be moved
            if (size_class_ > max_snapshot_size_class) {
                // if (try_count % 100 == 0 && check_timeout(start, local_dereference_timeout)) {
                //     DEBUG_PANIC("Dereference timeout");
                //     return nullptr;
                // }
                continue;
            }
            // Allocate a new object in threadlocal cache and copy data to it
            auto new_obj = mm::l_thread_slab_cache->allocate_object_from_local(size_class_);
            if (new_obj == nullptr) {
                // If no avaliable space in threadlocal cache, wait the object to be moved
                if (try_count % 100 == 0 && check_timeout(start, local_dereference_timeout)) {
                    DEBUG_PANIC("Dereference timeout");
                    return nullptr;
                }
                continue;
            } else {
                DEBUG_ASSERT(address_prefix == (reinterpret_cast<uint64_t>(new_obj) & (~address_mask)), "Address prefix inconsistent");
                // Copy data to new object
                memcpy(new_obj, reinterpret_cast<void*>((_rp & address_mask) | address_prefix), mm::size_map.class_to_size(size_class_));
                // Set new pointer
                auto new_addr = reinterpret_cast<uint64_t>(new_obj) | (_rp & ~address_mask);
                auto cur_hot_byte = get_hotness_byte(_rp);
                uint64_t h_byte = 0;
                if (cur_hot_byte < 0xFF) {
                    h_byte = (cur_hot_byte + 1) & 0xFFULL;
                } else {
                    h_byte = 0xFF;
                }
                // Set A and P bit, H byte
                auto new_pointer = new_addr | access_mask | present_mask;
                new_pointer = set_hotness_byte(new_pointer, h_byte);
                // Unset M and E bit
                new_pointer &= ~(moving_mask | evicting_mask);
                auto res = cas_pointer(_rp, new_pointer);
                if (!res) {
                    // If failed, continue and try again
                    // common::info("Deallocate object");
                    mm::l_thread_slab_cache->deallocate_object(size_class_, new_obj);
                    // common::info("snapshot failed");
                    if (check_timeout(start, local_dereference_timeout)) {
                        DEBUG_PANIC("Dereference timeout");
                        return nullptr;
                    }
                    continue;
                } else {
                    // Success
                    #if (DEBUG_OBJ_METADATA)
                        pthread_spin_lock(&reverse_pointer_map_lock);
                        reverse_pointer_map.erase(reinterpret_cast<void*>((_rp & address_mask) | address_prefix));
                        reverse_pointer_map[new_obj] = this;
                        pthread_spin_unlock(&reverse_pointer_map_lock);
                    #endif

                    // ============================== Breakdown ==========================
                    #if (BREAKDOWN_EXP)
                    uint32_t access_latency = 0;
                    auto function_end = std::chrono::high_resolution_clock::now();
                    if (if_remote_access) {
                        auto elapsed_us = std::chrono::duration_cast<std::chrono::nanoseconds>(function_end - function_start);
                        auto local_dereference_time = std::chrono::duration_cast<std::chrono::nanoseconds>(function_end - start);
                        access_latency = elapsed_us.count();
                        breakdown.local_dereference = local_dereference_time.count();
                        breakdown.total = elapsed_us.count();
                        breakdown.size_class = size_class_;
                        remote_dereference_breakdown_per_thread[breakdown_exp_thread_id].push_back(breakdown);
                    } else {
                        auto elapsed_us = std::chrono::duration_cast<std::chrono::nanoseconds>(function_end - function_start);
                        access_latency = elapsed_us.count();
                    }
                    // access_swap_in_object_record(access_latency - breakdown.wait_memory_free);
                    access_swap_in_object_record(access_latency);
                    #endif
                    // ============================== Breakdown ==========================
                    return new_obj;
                }
            }
        }

        // Set A bit and H byte
        auto cur_hot_byte = get_hotness_byte(_rp);
        uint64_t h_byte = 0;
        if (cur_hot_byte < 0xFF) {
            h_byte = (cur_hot_byte + 1) & 0xFFULL;
        }
        auto _rp_a = _rp | access_mask;
        auto _rp_h = set_hotness_byte(_rp_a, h_byte);
        auto res = cas_pointer(_rp, _rp_h);
        if (res) {
            // Success
            // ============================== Breakdown ==========================
            #if (BREAKDOWN_EXP)
            uint32_t access_latency = 0;
            if (if_remote_access) {
                auto function_end = std::chrono::high_resolution_clock::now();
                auto elapsed_us = std::chrono::duration_cast<std::chrono::nanoseconds>(function_end - function_start);
                auto local_dereference_time = std::chrono::duration_cast<std::chrono::nanoseconds>(function_end - start);
                access_latency = elapsed_us.count();
                breakdown.local_dereference = local_dereference_time.count();
                breakdown.total = elapsed_us.count();
                breakdown.size_class = size_class_;
                remote_dereference_breakdown_per_thread[breakdown_exp_thread_id].push_back(breakdown);
            } else {
                auto function_end = std::chrono::high_resolution_clock::now();
                auto elapsed_us = std::chrono::duration_cast<std::chrono::nanoseconds>(function_end - function_start);
                access_latency = elapsed_us.count();
            }
            // access_swap_in_object_record(access_latency - breakdown.wait_memory_free);
            access_swap_in_object_record(access_latency);
            #endif
            // ============================== Breakdown ==========================
            return reinterpret_cast<void*>((_rp & address_mask) | address_prefix);
        }
        // If failed, continue and try again
        if (check_timeout(start, local_dereference_timeout)) {
            DEBUG_PANIC("Dereference timeout");
            return nullptr;
        }
    }
}

void RemotablePointer::cancel_dereference() {
    // Clear A bit
    uint64_t _rp = pointer_.load();
    DEBUG_ASSERT(_rp & access_mask, "Access bit should be set");
    auto res = cas_pointer(_rp, _rp & ~access_mask);
    if (!res) {
        DEBUG_PANIC("Cancel dereference failed");
    }

}

void RemotablePointer::free() {
    auto start = std::chrono::high_resolution_clock::now();
    #if (DEBUG_OBJ_METADATA)
        pthread_spin_lock(&reverse_pointer_map_lock);
        reverse_pointer_map.erase(reinterpret_cast<void*>((pointer_.load() & address_mask) | address_prefix));
        pthread_spin_unlock(&reverse_pointer_map_lock);
    #endif

    while (true) {
        auto cur_time = std::chrono::high_resolution_clock::now();
        // get elapsed time in us
        auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(cur_time - start);
        if (elapsed_us.count() > 100) {
            DEBUG_PANIC("Free timeout");
            return;
        }
        uint64_t _rp = pointer_.load();
        // If M or E bit is set, wait
        if (_rp & moving_mask || _rp & evicting_mask) {
            continue;
        }

        DEBUG_ASSERT((_rp & access_mask) == 0, "Access bit should not be set");

        // Set P bit to 0 and address to FFFF...
        auto res = cas_pointer(_rp, address_mask);
        if (res) {
            // Success
            return;
        }
    }
}

} // namespace safe