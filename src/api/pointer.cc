#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/global_slab_cache.hh"
#include "mm/sizemap.hh"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <pthread.h>
#include <sys/types.h>
#include "mm/mm.hh"
#include "net/net_resource.hh"

namespace safe {

uint64_t RemotablePointer::address_prefix = 0;
pthread_spinlock_t reverse_pointer_map_lock;
std::unordered_map<void*, RemotablePointer*> reverse_pointer_map;
Granularity granularity = slab_granularity;

void reverse_pointer_map_init() {
    if (pthread_spin_init(&reverse_pointer_map_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
        DEBUG_PANIC("Failed to initialize reverse pointer map lock");
    }
    reverse_pointer_map.clear();
}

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

// Access remote object by fetching whole slab
void RemotablePointer::fetch_remote_slab(uint64_t remote_slab_id,
                       std::chrono::high_resolution_clock::time_point start,
                       uint32_t remote_dereference_timeout) {
    // Get slab metadata from slabid_to_slab_map
    auto slab_m = mm::find_slab(remote_slab_id);
    if (slab_m == nullptr || slab_m->get_stat() == mm::SlabStatus::FREE || slab_m->get_stat() == mm::SlabStatus::TRANSFERRING) {
        // If slab transfering or free, wait until P bit is set
        while (true) {
            auto _rp = pointer_.load();
            if (_rp & present_mask) {
                break;
            }
            if (check_timeout(start, remote_dereference_timeout)) {
                DEBUG_PANIC("Remote Dereference timeout");
                return;
            }
        }
        return;
    }

    // If not, start transferring slab
    slab_m->set_stat(mm::SlabStatus::TRANSFERRING);
    // Allocate a new slab in local
    auto new_slab = mm::l_pageheap->allocate_slab(slab_m->get_num_pages());
    new_slab->set_stat(mm::SlabStatus::THREAD_LOCAL);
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
    // TODO: sge.lkey = new_slab->get_mr()->lkey;
    // Add mr in slab metadata

    ibv_send_wr wr;
    memset(&wr, 0, sizeof(wr));
    wr.wr_id = net::tl_net_res->next_wr_id++;
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.opcode = IBV_WR_RDMA_READ;
    wr.send_flags = IBV_SEND_SIGNALED;
    wr.wr.rdma.remote_addr = (uint64_t)slab_m->get_start_addr();
    // TODO: wr.wr.rdma.rkey = slab_m->get_mr()->rkey;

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

    // Set all remotablepointer in the slab to local
    // Set bitmap in slab metadata
    // Add slab back to global slab list
    mm::global_slab_cache.push_back_small_object_slab(slab_m->get_size_class(), new_slab);
    // Remove slab from slabid_to_slab_map
    mm::remove_slab_from_map(remote_slab_id);
    // release remote slab
        // mm::r_pageheap->release_slab(remote_node_id, slab_m);
}

void* RemotablePointer::dereference(uint32_t object_allocation_timeout) {
    uint32_t local_dereference_timeout = 500; // 500 us
    uint32_t remote_dereference_timeout = 2000; // 1000 us
    // start time us
    auto start = std::chrono::high_resolution_clock::now();
    while (true) {
        // Load Pointer
        uint64_t _rp = pointer_.load();

        // If P bit unset, fetch the whole slab
        // And try again
        if (!(_rp & present_mask)) {
            uint64_t slab_id = _rp & slab_id_mask;
            fetch_remote_slab(slab_id, start, remote_dereference_timeout);
            continue;
        }

        // Check if M or E bit is set
        if (_rp & moving_mask || _rp & evicting_mask) {
            // If not small object, wait the object to be moved
            if (size_class_ >= mm::size_map.get_size_class_num()) {
                if (check_timeout(start, local_dereference_timeout)) {
                    DEBUG_PANIC("Dereference timeout");
                    return nullptr;
                }
                continue;
            }
            // Allocate a new object in threadlocal cache and copy data to it
            auto new_obj = mm::l_thread_slab_cache->allocate_object_from_local(size_class_);
            if (new_obj == nullptr) {
                // If no avaliable space in threadlocal cache, wait the object to be moved
                if (check_timeout(start, local_dereference_timeout)) {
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
                    common::info("snapshot failed");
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
            // ========================== Dereference Time ===============================
            // auto cur_time = std::chrono::high_resolution_clock::now();
            // // get elapsed time in ns
            // auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(cur_time - start);
            // static uint64_t total_time = 0;
            // static uint64_t total_count = 0;
            // static uint64_t max = 0;
            // if (elapsed_ns.count() > max) {
            //     max = elapsed_ns.count();
            //     common::info("Max dereference time %d ns", max);
            // }
            // total_count++;
            // total_time += elapsed_ns.count();
            // if (total_count % 10000 == 0) {
            //     common::info("Average dereference time %d ns", total_time / total_count);
            // }
            // ========================== Dereference Time ===============================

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