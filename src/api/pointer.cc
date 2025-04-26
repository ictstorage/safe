#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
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
#include <memory>
#include <pthread.h>
#include <sys/types.h>
#include <unordered_map>
#include <vector>
#include "mm/mm.hh"
#include "mm/slab.hh"
#include "net/net_resource.hh"

namespace safe {

uint64_t RemotablePointer::address_prefix = 0;
pthread_spinlock_t reverse_pointer_map_lock;
std::unordered_map<void*, RemotablePointer*> reverse_pointer_map;
Granularity granularity_ = slab_granularity;

// For object on remote node
pthread_spinlock_t remote_reverse_pointer_map_lock;
// Slab ID << 13 + Object Slot -> RemotablePointer *
std::unordered_map<uint64_t, RemotablePointer*> remote_reverse_pointer_map;

#if (BREAKDOWN_EXP)
pthread_spinlock_t remote_dereference_breakdown_lock;
std::vector<RemoteDereferenceBreakDown> remote_dereference_breakdown;
union slab_access_stat {
    struct swap_in_slab {
        int slab_size;
        std::atomic<int> access_size;
        int swap_in_slab_latency;
    } swap_in_slab;
    struct swap_in_object {
        std::atomic<int> accumulated_access_latency;
    } swap_in_object;
};
std::unordered_map<uint64_t, slab_access_stat *> slab_access_stats;
pthread_spinlock_t slab_access_stats_lock;
std::atomic<uint64_t> swap_in_data_amount{0};
#endif

volatile int eval = 0;

void dump_breakdown() {
#if (BREAKDOWN_EXP)
    // Open file for writing
    common::info("Dumping remote dereference breakdown");
    FILE *fp = fopen("remote_dereference_breakdown.txt", "w");
    if (fp == nullptr) {
        common::error("Failed to open file for writing");
        return;
    }

    // Write breakdown data to file
    pthread_spin_lock(&remote_dereference_breakdown_lock);
    for (const auto &breakdown : remote_dereference_breakdown) {
        fprintf(fp, "%u %u %u %u %u %u %u %u %d\n", breakdown.wait_other_thread_fetch_slab,
                breakdown.wait_memory_free, breakdown.slab_allocation, breakdown.slab_transfer,
                breakdown.pointer_set_local, breakdown.release_resource, breakdown.local_dereference, breakdown.total, breakdown.size_class);
    }
    fclose(fp);
    common::info("Dumped remote dereference breakdown");

    common::info("Dump slab access stats");
    FILE *fp2 = fopen("slab_access_stats.txt", "w");
    if (fp2 == nullptr) {
        common::error("Failed to open file for writing");
        return;
    }
    pthread_spin_lock(&slab_access_stats_lock);
    for (const auto &it : slab_access_stats) {
        auto slab_stat = it.second;
        if (granularity_ == slab_granularity) {
            fprintf(fp2, "%lu %d %d %d\n", it.first, slab_stat->swap_in_slab.slab_size,
                    slab_stat->swap_in_slab.access_size.load(), slab_stat->swap_in_slab.swap_in_slab_latency);
        } else {
            // Object granularity
            fprintf(fp2, "%lu %d\n", it.first, slab_stat->swap_in_object.accumulated_access_latency.load());
        }
    }
    common::info("Swap in data amount: %lu", swap_in_data_amount.load());
    exit(0);
#endif
}

void reverse_pointer_map_init() {
#if (BREAKDOWN_EXP)
    if (pthread_spin_init(&remote_dereference_breakdown_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
        DEBUG_PANIC("Failed to initialize remote dereference breakdown lock");
    }
    if (pthread_spin_init(&slab_access_stats_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
        DEBUG_PANIC("Failed to initialize slab access stats lock");
    }
#endif
    if (pthread_spin_init(&reverse_pointer_map_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
        DEBUG_PANIC("Failed to initialize reverse pointer map lock");
    }
    reverse_pointer_map.clear();
    if (pthread_spin_init(&remote_reverse_pointer_map_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
        DEBUG_PANIC("Failed to initialize remote reverse pointer map lock");
    }
    remote_reverse_pointer_map.clear();
}

#if (BREAKDOWN_EXP)
    void swap_in_slab_record(uint64_t slab_id, uint32_t size_class) {
        pthread_spin_lock(&slab_access_stats_lock);
        auto it = slab_access_stats.find(slab_id);
        if (it == slab_access_stats.end()) {
            auto slab_stat = new slab_access_stat;
            memset(slab_stat, 0, sizeof(slab_access_stat));
            slab_stat->swap_in_slab.slab_size = mm::size_map.class_to_pages(size_class) * mm::page_size_;
            slab_access_stats[slab_id] = slab_stat;
        }
        pthread_spin_unlock(&slab_access_stats_lock);
    }

    void RemotablePointer::swap_in_object_record(uint64_t slab_id) {
        if_swapped_in = true;
        swap_in_slab_id = slab_id;
        if_accessed_after_swap_in = false;
    }
    void RemotablePointer::access_swap_in_object_record(uint32_t access_latency) {
        if (if_swapped_in && !if_accessed_after_swap_in) {
            slab_access_stat * slab_stat = nullptr;
            pthread_spin_lock(&slab_access_stats_lock);
            auto it = slab_access_stats.find(swap_in_slab_id);
            if (it != slab_access_stats.end()) {
                slab_stat = it->second;
            } else {
                DEBUG_PANIC("Slab access stat not found");
            }
            pthread_spin_unlock(&slab_access_stats_lock);

            if (granularity_ == slab_granularity) {
                slab_stat->swap_in_slab.access_size += mm::size_map.class_to_size(size_class_);
                DEBUG_ASSERT(slab_stat->swap_in_slab.access_size <= slab_stat->swap_in_slab.slab_size, "Access size should not exceed slab size");
                slab_stat->swap_in_slab.swap_in_slab_latency += access_latency;
            } else {
                slab_stat->swap_in_object.accumulated_access_latency += access_latency;
            }
            if_accessed_after_swap_in = true;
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

    pthread_spin_lock(&reverse_pointer_map_lock);
    reverse_pointer_map[object_addr] = this;
    pthread_spin_unlock(&reverse_pointer_map_lock);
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

// Access remote object by fetching a single object
#if (BREAKDOWN_EXP)
void RemotablePointer::fetch_remote_object(uint64_t remote_slab_id, uint32_t offset,
    std::chrono::high_resolution_clock::time_point start,
    uint32_t remote_dereference_timeout, RemoteDereferenceBreakDown &breakdown) {
#else
void RemotablePointer::fetch_remote_object(uint64_t remote_slab_id, uint32_t offset,
    std::chrono::high_resolution_clock::time_point start,
    uint32_t remote_dereference_timeout) {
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

    // Allocate a new object in threadlocal cache
    void *local_obj_addr = nullptr;
    uint32_t local_object_lkey = 0;
    #if (BREAKDOWN_EXP)
    auto start_allocation_time = std::chrono::high_resolution_clock::now();
    auto last_allocation_time = start_allocation_time;
    #endif
    while (!local_obj_addr) {
        auto obj_ = mm::l_thread_slab_cache->allocate_object_with_lkey(size_class_);
        local_obj_addr = obj_.ptr;
        local_object_lkey = obj_.lkey;
        if (local_obj_addr == nullptr) {
            if (check_timeout(start, remote_dereference_timeout)) {
                DEBUG_PANIC("Dereference timeout");
                return;
            }
            #if (BREAKDOWN_EXP)
            last_allocation_time = std::chrono::high_resolution_clock::now();
            #endif
        }
    }
    // ==================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur = std::chrono::high_resolution_clock::now();
    auto duration_wait = std::chrono::duration_cast<std::chrono::nanoseconds>(last_allocation_time - start_allocation_time);
    breakdown.wait_memory_free += duration_wait.count();
    auto duration_allocation = std::chrono::duration_cast<std::chrono::nanoseconds>(cur - last_allocation_time);
    breakdown.slab_allocation += duration_allocation.count();
    #endif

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

    // ============================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur2 = std::chrono::high_resolution_clock::now();
    auto duration_transfer = std::chrono::duration_cast<std::chrono::nanoseconds>(cur2 - cur);
    breakdown.slab_transfer += duration_transfer.count();
    #endif
    // ============================== Breakdown ==========================

    // Set new pointer
    pthread_spin_lock(&remote_reverse_pointer_map_lock);
    auto key = (remote_slab_id << 13) | offset;
    remote_reverse_pointer_map.erase(key);
    pthread_spin_unlock(&remote_reverse_pointer_map_lock);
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
    pthread_spin_lock(&reverse_pointer_map_lock);
    reverse_pointer_map[local_obj_addr] = this;
    pthread_spin_unlock(&reverse_pointer_map_lock);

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
    if (slab_remote->is_empty()) {
        auto __slab = mm::find_slab_and_remove(remote_slab_id);
        DEBUG_ASSERT(__slab == slab_remote, "Slab should be the same");
        mm::r_pageheaps[remote_node_id]->release_slab(slab_remote);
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
    auto slab_m = mm::find_slab_and_remove(remote_slab_id);
    if (slab_m == nullptr) {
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

        // ============================== Breakdown ==========================
        #if (BREAKDOWN_EXP)
        cur = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(cur - start);
        breakdown.wait_other_thread_fetch_slab += duration.count();
        #endif
        // ============================== Breakdown ==========================
        return;
    }

    // Wait slab status to be REMOTE
    while (true) {
        auto s = slab_m->get_stat();
        if (s == mm::SlabStatus::REMOTE) {
            break;
        }
        if (s == mm::SlabStatus::TRANSFERRING) {
            // If slab is transferring, wait until P bit is set
            DEBUG_PANIC("Should not be transferring");
        }
        if (check_timeout(start, remote_dereference_timeout)) {
            common::info("Remote Dereference timeout, slab id: %lu", remote_slab_id);
            DEBUG_PANIC("Remote Dereference timeout");
            return;
        }
    }

    // ==================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    swap_in_data_amount.fetch_add(slab_m->get_num_pages() * mm::page_size_);
    #endif
    // ==================== Breakdown ==========================

    // If not, start transferring slab
    int expected = 0;
    auto cas_res = slab_m->remote_access_count.compare_exchange_strong(expected, 1);
    if (!cas_res) {
        common::error("Remote access count should be 0, remote access count: %d", slab_m->remote_access_count.load());
        DEBUG_PANIC("Remote access count should be 0");
        exit(1);
    }

    slab_m->set_stat(mm::SlabStatus::TRANSFERRING);
    // Allocate a new slab in local
    mm::Slab *new_slab;
    auto start_allocation_time = std::chrono::high_resolution_clock::now();
    auto last_allocation_time = start_allocation_time;
    while (true) {
        new_slab = mm::l_pageheap->allocate_slab(slab_m->get_num_pages());
        if (new_slab != nullptr) {
            //=============================== Breakdown ==========================
            #if (BREAKDOWN_EXP)
            cur = std::chrono::high_resolution_clock::now();
            auto duration_wait = std::chrono::duration_cast<std::chrono::nanoseconds>(last_allocation_time - start_allocation_time);
            auto duration_allocation = std::chrono::duration_cast<std::chrono::nanoseconds>(cur - last_allocation_time);
            breakdown.wait_memory_free += duration_wait.count();
            breakdown.slab_allocation += duration_allocation.count();
            #endif
            // ============================== Breakdown ==========================
            break;
        }
        if (check_timeout(start, remote_dereference_timeout)) {
            common::error("Allocate slab too long in remote dereference, page num: %d", slab_m->get_num_pages());
            mm::l_pageheap->print_pageheap_slab_num();
            DEBUG_PANIC("Allocate slab too long in remote dereference");
            exit(1);
        }
        last_allocation_time = std::chrono::high_resolution_clock::now();
    }

    new_slab->set_size_class(slab_m->get_size_class());
    void *new_slab_addr = new_slab->get_start_addr();
    // Swap in the slab
    int remote_node_id = slab_m->get_node_id();
    auto rc = net::tl_net_res->rcs[remote_node_id];
    // Send rdma_read request to remote node
    ibv_qp *qp = rc->get_qp();
    DEBUG_ASSERT(qp, "QP is nullptr");
    ibv_sge sge;
    memset(&sge, 0, sizeof(sge));
    sge.addr = (uintptr_t)new_slab_addr;
    sge.length = slab_m->get_num_pages() * mm::page_size_;
    sge.lkey = new_slab->lkey;

    ibv_send_wr wr;
    memset(&wr, 0, sizeof(wr));
    wr.wr_id = net::tl_net_res->next_wr_id++;
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.opcode = IBV_WR_RDMA_READ;
    wr.send_flags = IBV_SEND_SIGNALED;
    wr.wr.rdma.remote_addr = (uint64_t)slab_m->get_start_addr();
    wr.wr.rdma.rkey = slab_m->rkey;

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
    auto duration_transfer = std::chrono::duration_cast<std::chrono::nanoseconds>(cur2 - cur);
    breakdown.slab_transfer += duration_transfer.count();
    #endif
    // ============================== Breakdown ==========================

    #if (BREAKDOWN_EXP)
        swap_in_slab_record(remote_slab_id, slab_m->get_size_class());
    #endif

    DEBUG_ASSERT(slab_m, "Slab is nullptr");
    DEBUG_ASSERT((pointer_.load() & present_mask) == 0, "Pointer should not be present now");
    // Set all remotablepointer in the slab to local
    auto size_class = slab_m->get_size_class();
    for (int i = 0; i < mm::size_map.get_object_num_per_slab(size_class); i++) {
        // Get RemotablePointer * from remote_reverse_pointer_map
        auto key = (remote_slab_id << 13) | i;
        pthread_spin_lock(&remote_reverse_pointer_map_lock);
        auto it = remote_reverse_pointer_map.find(key);
        if (it == remote_reverse_pointer_map.end()) {
            DEBUG_ASSERT(slab_m->test_slot(i) == 0, "Cannot find RemotablePointer in remote_reverse_pointer_map for a used slot");
            pthread_spin_unlock(&remote_reverse_pointer_map_lock);
            // Set bitmap in slab metadata
            DEBUG_ASSERT(!new_slab->test_slot(i), "Slot should not be marked");
            new_slab->clear_slot(i);
            continue;
        }
        auto rp = it->second;
        remote_reverse_pointer_map.erase(key);
        pthread_spin_unlock(&remote_reverse_pointer_map_lock);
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
        // Use store instead of cas
        // rp->pointer_.store(new_pointer_content);
        pthread_spin_lock(&reverse_pointer_map_lock);
        reverse_pointer_map[reinterpret_cast<void*>(obj_new_addr)] = rp;
        pthread_spin_unlock(&reverse_pointer_map_lock);

        // Set bitmap in slab metadata
        new_slab->mark_slot(i);
    }

    //=============================== Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur3 = std::chrono::high_resolution_clock::now();
    auto duration_pointer_set = std::chrono::duration_cast<std::chrono::nanoseconds>(cur3 - cur2);
    breakdown.pointer_set_local += duration_pointer_set.count();
    #endif
    // ============================== Breakdown ==========================

    auto slab_size_class = slab_m->get_size_class();
    // Add slab back to global slab list
    mm::global_slab_cache.push_back_small_object_slab(slab_size_class, new_slab);
    // release remote slab
    mm::r_pageheaps[remote_node_id]->release_slab(slab_m);

    //================================ Breakdown ==========================
    #if (BREAKDOWN_EXP)
    auto cur4 = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(cur4 - cur3);
    breakdown.release_resource += duration.count();
    #endif
    // ============================== Breakdown ==========================

}

void* RemotablePointer::dereference(uint32_t object_allocation_timeout) {
    uint32_t local_dereference_timeout = 1000000; // 1s
    // TODO: Why remote dereference time is so long?
    // Track all dereference time more than 5s, and find the root cause
    uint32_t remote_dereference_timeout = 10000000; // 2000 us
    uint32_t max_snapshot_size_class = mm::size_map.get_size_class(1 * KiB) - 1;
    // start time us
    auto start = std::chrono::high_resolution_clock::now();
    int try_count = 0;
#if (BREAKDOWN_EXP)
    RemoteDereferenceBreakDown breakdown;
    int if_remote_access = 0;
    auto function_start = start;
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
            uint64_t slab_id = _rp & slab_id_mask;
            if (granularity_ == slab_granularity) {
                #if (BREAKDOWN_EXP)
                if (eval) {
                    if_remote_access = 1;
                }
                fetch_remote_slab(slab_id, start, remote_dereference_timeout, breakdown);
                #else
                fetch_remote_slab(slab_id, start, remote_dereference_timeout);
                #endif
            } else {
                uint32_t offset = get_object_slot(_rp);
                #if (BREAKDOWN_EXP)
                if (eval) {
                    if_remote_access = 1;
                }
                fetch_remote_object(slab_id, offset, start, remote_dereference_timeout, breakdown);
                #else
                fetch_remote_object(slab_id, offset, start, remote_dereference_timeout);
                #endif
            }
            start = std::chrono::high_resolution_clock::now();
            continue;
        }

        // Check if M or E bit is set
        if (_rp & moving_mask || _rp & evicting_mask) {
            // If not small object, wait the object to be moved
            if (size_class_ > max_snapshot_size_class) {
                if (try_count % 100 == 0 && check_timeout(start, local_dereference_timeout)) {
                    DEBUG_PANIC("Dereference timeout");
                    return nullptr;
                }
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
                    mm::l_thread_slab_cache->deallocate_object(size_class_, new_obj);
                    // common::info("snapshot failed");
                    if (check_timeout(start, local_dereference_timeout)) {
                        DEBUG_PANIC("Dereference timeout");
                        return nullptr;
                    }
                    continue;
                } else {
                    // Success
                    pthread_spin_lock(&reverse_pointer_map_lock);
                    reverse_pointer_map.erase(reinterpret_cast<void*>((_rp & address_mask) | address_prefix));
                    reverse_pointer_map[new_obj] = this;
                    pthread_spin_unlock(&reverse_pointer_map_lock);

                    // ============================== Breakdown ==========================
                    #if (BREAKDOWN_EXP)
                    uint32_t access_latency = 0;
                    if (if_remote_access) {
                        auto function_end = std::chrono::high_resolution_clock::now();
                        auto elapsed_us = std::chrono::duration_cast<std::chrono::nanoseconds>(function_end - function_start);
                        access_latency = elapsed_us.count();
                        auto local_dereference_time = std::chrono::duration_cast<std::chrono::nanoseconds>(function_end - start);
                        breakdown.local_dereference = local_dereference_time.count();
                        breakdown.total = elapsed_us.count();
                        breakdown.size_class = size_class_;
                        pthread_spin_lock(&remote_dereference_breakdown_lock);
                        remote_dereference_breakdown.push_back(breakdown);
                        pthread_spin_unlock(&remote_dereference_breakdown_lock);
                    }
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
                access_latency = elapsed_us.count();
                auto local_dereference_time = std::chrono::duration_cast<std::chrono::nanoseconds>(function_end - start);
                breakdown.local_dereference = local_dereference_time.count();
                breakdown.total = elapsed_us.count();
                breakdown.size_class = size_class_;
                pthread_spin_lock(&remote_dereference_breakdown_lock);
                remote_dereference_breakdown.push_back(breakdown);
                pthread_spin_unlock(&remote_dereference_breakdown_lock);
            }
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
    pthread_spin_lock(&reverse_pointer_map_lock);
    reverse_pointer_map.erase(reinterpret_cast<void*>((pointer_.load() & address_mask) | address_prefix));
    pthread_spin_unlock(&reverse_pointer_map_lock);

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