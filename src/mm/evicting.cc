#include "mm/evicting.hh"
#include "api/api.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/global_slab_cache.hh"
#include "mm/page.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include "mm/mm.hh"
#include "net/net_resource.hh"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <isa-l/erasure_code.h>
#include <pthread.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>
#include "swap/ec_stripe.hh"

namespace mm {

thread_local Evicting *evicting_instance = nullptr;
volatile int evicting_termination = 0;

void Evicting::evicting_execute(int min_evicting_size) {
    safe::safe_mutator_register();
    int max_batch_num_ = 256;
    int min_evicting_size_class = size_map.get_size_class(min_evicting_size);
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

    while (!evicting_termination) {
        // Iterate all size classes from large to small
        auto used_page_ratio = l_pageheap->get_used_page_ratio();
        if (used_page_ratio < 0.7) {
            // If free page ratio is low, sleep for a while
            usleep(1000 * 100);
            continue;
        }
        int evicted_pages_amount = 0;
        // auto evicted_pages_amount = evicting_instance->evict_cold_slabs(min_evicting_size_class);
        for (int i = size_map.get_size_class_num() - 1; i >= min_evicting_size_class; i--) {
            auto evicted_pages = evicting_instance->evicting_one_size_class(i);
            evicted_pages_amount += evicted_pages;
            if (evicting_termination) {
                safe::safe_mutator_unregister();
                return;
            }
        }
        used_page_ratio = l_pageheap->get_used_page_ratio();
        if (evicted_pages_amount < (1 * MiB / page_size_) && used_page_ratio > 0.95) {
            // Start evicting non-cold slabs
            evicting_instance->evict_non_cold_slabs(min_evicting_size_class);
        }
    }
    safe::safe_mutator_unregister();
}

/*
    1. Find the largest k-slabs-set from the global slab list
    2. Evict the slab to remote node
    3. Check if free page ratio is lower than 0.9
    4. if yes, return
*/
int Evicting::evict_cold_slabs(int min_evicting_size_class) {
    int evicted_limit = 512 * MiB / mm::page_size_;
    int evicted_pages = 0;
    while (true) {
        if (evicting_termination) {
            return evicted_pages;
        }

        int batch_num = ec::ec_k;
        auto res = 0;
        int size_class = size_map.get_size_class_num();
        for (int i = size_map.get_size_class_num() - 1; i >= min_evicting_size_class; i--) {
            res = global_slab_cache.batch_remove_tail_cold_small_object_slab(i, batch_num, cold_slabs_batch);
            if (res) {
                size_class = i;
                break;
            }
        }
        if (!res) {
            return evicted_pages;
        }
        Slab *slabs[ec::ec_m];
        Slab *remote_slabs[ec::ec_m];
        uint64_t remote_slab_id[ec::ec_m];
        auto page_num = cold_slabs_batch[0]->get_num_pages();
        DEBUG_ASSERT(size_class == cold_slabs_batch[0]->get_size_class(), "Size class should be the same");
        // Allocate remote slabs
        for (int i = 0; i < ec::ec_m; i++) {
            if (i < ec::ec_k) {
                slabs[i] = cold_slabs_batch[i];
            } else {
                slabs[i] = evicting_instance->parity_slabs[i - ec::ec_k];
            }

            auto remote_slab = r_pageheaps[i]->allocate_slab(page_num);
            if (remote_slab == nullptr) {
                common::error("Failed to allocate remote slab from node id: %d", i);
                for (int i = 0; i < ec::ec_m; i++) {
                    common::error("Remote pageheap free page num: %d", r_pageheaps[i]->get_free_page_num());
                }
                DEBUG_PANIC("Failed to allocate remote slab");
                exit(1);
            }
            remote_slab->set_size_class(size_class);
            auto r_slab_id = get_new_remote_slab_id();
            add_slab_to_map(r_slab_id, remote_slab);
            remote_slabs[i] = remote_slab;
            remote_slab_id[i] = r_slab_id;
        }
        DEBUG_ASSERT(remote_slabs[0], "Remote slab should not be null");
        // Evict cold slabs to remote node
        evict_cold_slabs_set(slabs, remote_slabs, remote_slab_id);
        // Update the slab status
        for (int i = 0; i < ec::ec_k; i++) {
            auto slab = cold_slabs_batch[i];
            auto remote_slab = remote_slabs[i];
            remote_slab->set_stat(SlabStatus::REMOTE);
            // Return the slab to pageheap
            l_pageheap->release_slab(slab);
        }
        for (int i = ec::ec_k; i < ec::ec_m; i++) {
            auto remote_slab = remote_slabs[i];
            remote_slab->set_stat(SlabStatus::PARITY);
        }
        auto used_page_ratio = l_pageheap->get_used_page_ratio();
        evicted_pages += ec::ec_k * page_num;
        if (evicted_pages >= evicted_limit || used_page_ratio < 0.7) {
            break;
        }
    }
    return evicted_pages;
}


/*
    1. Find the largest k-slabs-set from the global slab list
    2. Evict the slab to remote node
    3. Check if free page ratio is lower than 0.9
    4. if yes, return
*/
void Evicting::evict_non_cold_slabs(int min_evicting_size_class) {
    int evicted_limit = 128 * MiB / mm::page_size_;
    int evicted_pages = 0;
    while (true) {
        if (evicting_termination) {
            return;
        }

        int batch_num = ec::ec_k;
        auto res = 0;
        int size_class = size_map.get_size_class_num();
        for (int i = size_map.get_size_class_num() - 1; i >= min_evicting_size_class; i--) {
            res = global_slab_cache.batch_remove_tail_normal_small_object_slab(i, batch_num, cold_slabs_batch);
            if (res) {
                size_class = i;
                break;
            }
        }
        if (!res) {
            return;
        }
        Slab *slabs[ec::ec_m];
        Slab *remote_slabs[ec::ec_m];
        uint64_t remote_slab_id[ec::ec_m];
        auto page_num = cold_slabs_batch[0]->get_num_pages();
        DEBUG_ASSERT(size_class == cold_slabs_batch[0]->get_size_class(), "Size class should be the same");
        // Allocate remote slabs
        for (int i = 0; i < ec::ec_m; i++) {
            if (i < ec::ec_k) {
                slabs[i] = cold_slabs_batch[i];
            } else {
                slabs[i] = evicting_instance->parity_slabs[i - ec::ec_k];
            }

            auto remote_slab = r_pageheaps[i]->allocate_slab(page_num);
            if (remote_slab == nullptr) {
                common::error("Failed to allocate remote slab from node id: %d", i);
                for (int i = 0; i < ec::ec_m; i++) {
                    common::error("Remote pageheap free page num: %d", r_pageheaps[i]->get_free_page_num());
                }
                DEBUG_PANIC("Failed to allocate remote slab");
                exit(1);
            }
            remote_slab->set_size_class(size_class);
            auto r_slab_id = get_new_remote_slab_id();
            add_slab_to_map(r_slab_id, remote_slab);
            remote_slabs[i] = remote_slab;
            remote_slab_id[i] = r_slab_id;
        }
        DEBUG_ASSERT(remote_slabs[0], "Remote slab should not be null");
        // Evict cold slabs to remote node
        evict_cold_slabs_set(slabs, remote_slabs, remote_slab_id);
        // Update the slab status
        for (int i = 0; i < ec::ec_k; i++) {
            auto slab = cold_slabs_batch[i];
            auto remote_slab = remote_slabs[i];
            remote_slab->set_stat(SlabStatus::REMOTE);
            // Return the slab to pageheap
            l_pageheap->release_slab(slab);
        }
        for (int i = ec::ec_k; i < ec::ec_m; i++) {
            auto remote_slab = remote_slabs[i];
            remote_slab->set_stat(SlabStatus::PARITY);
        }
        auto used_page_ratio = l_pageheap->get_used_page_ratio();
        evicted_pages += ec::ec_k * page_num;
        if (evicted_pages >= evicted_limit || used_page_ratio < 0.9) {
            break;
        }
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
    while (!evicting_termination) {
        int batch_num = ec::ec_k;
        auto res = global_slab_cache.batch_remove_tail_cold_small_object_slab(size_class, batch_num, cold_slabs_batch);
        if (!res) {
            break;
        }

        Slab *slabs[ec::ec_m];
        Slab *remote_slabs[ec::ec_m];
        uint64_t remote_slab_id[ec::ec_m];
        auto page_num = cold_slabs_batch[0]->get_num_pages();
        // Allocate remote slabs
        for (int i = 0; i < ec::ec_m; i++) {
            if (i < ec::ec_k) {
                slabs[i] = cold_slabs_batch[i];
            } else {
                slabs[i] = evicting_instance->parity_slabs[i - ec::ec_k];
            }

            auto remote_slab = r_pageheaps[i]->allocate_slab(page_num);
            if (remote_slab == nullptr) {
                common::error("Failed to allocate remote slab from node id: %d", i);
                for (int i = 0; i < ec::ec_m; i++) {
                    common::error("Remote pageheap free page num: %d", r_pageheaps[i]->get_free_page_num());
                }
                DEBUG_PANIC("Failed to allocate remote slab");
                exit(1);
            }
            remote_slab->set_size_class(size_class);
            auto r_slab_id = get_new_remote_slab_id();
            add_slab_to_map(r_slab_id, remote_slab);
            remote_slabs[i] = remote_slab;
            remote_slab_id[i] = r_slab_id;
        }
        DEBUG_ASSERT(remote_slabs[0], "Remote slab should not be null");
        // Evict cold slabs to remote node
        evict_cold_slabs_set(slabs, remote_slabs, remote_slab_id);
        // Update the slab status
        for (int i = 0; i < ec::ec_k; i++) {
            auto slab = cold_slabs_batch[i];
            auto remote_slab = remote_slabs[i];
            remote_slab->set_stat(SlabStatus::REMOTE);
            // Return the slab to pageheap
            l_pageheap->release_slab(slab);
        }
        for (int i = ec::ec_k; i < ec::ec_m; i++) {
            auto remote_slab = remote_slabs[i];
            remote_slab->set_stat(SlabStatus::PARITY);
        }
        evcited += ec::ec_k * page_num;
        auto used_page_ratio = l_pageheap->get_used_page_ratio();
        if (used_page_ratio < 0.8) {
            break;
        }
    }
    return evcited;
}

void Evicting::evict_cold_slabs_set(Slab **slabs, Slab **remote_slabs, uint64_t *remote_slab_id) {
    // Set E bit to slabs
    auto slab_num = ec::ec_k;
    auto size_class = slabs[0]->get_size_class();
    auto object_num = size_map.get_object_num_per_slab(size_class);
    std::vector<safe::RemotablePointer*> rps;
    std::vector<uint64_t> e_pointer_contents; // Pointer contents with E bit set
    rps.resize(object_num * slab_num);
    e_pointer_contents.resize(object_num * slab_num);

    for (int i = 0; i < slab_num; i++) {
        auto slab = slabs[i];
        for (int j = 0; j < object_num; j++) {
            // Get RemotablePointer from reverse_pointer_map
            pthread_spin_lock(&safe::reverse_pointer_map_lock);
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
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
            pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            auto rp = it->second;
            rps[i * object_num + j] = rp;

            // Set E bit
            while (true) {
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

    // Poll send completion
    // Wait for all send requests to complete
    ibv_wc wcs[16];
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
    }

    // Poll send completion
    // Wait for all send requests to complete
    complete_num = 0;
    memset(wcs, 0, sizeof(wcs));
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
    } while (complete_num < ec::ec_p);

    // Update RemotablePointers to remote slab
    for (int i = 0; i < slab_num; i++) {
        auto slab = slabs[i];
        auto remote_slab = remote_slabs[i];
        auto r_slab_id = remote_slab_id[i];
        auto object_num = size_map.get_object_num_per_slab(size_class);
        for (int j = 0; j < object_num; j++) {
            // Set remote_reverse_pointer_map before setting RemotablePointer
            auto rp = rps[i * object_num + j];
            if (rp == nullptr) {
                continue;
            }
            auto key = (r_slab_id << 13) | j;
            pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
            safe::remote_reverse_pointer_map[key] = rp;
            pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);

            // Set reverse_pointer_map
            void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + j * size_map.class_to_size(size_class));
            pthread_spin_lock(&safe::reverse_pointer_map_lock);
            safe::reverse_pointer_map.erase(obj_addr);
            pthread_spin_unlock(&safe::reverse_pointer_map_lock);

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
                pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
                safe::remote_reverse_pointer_map.erase(key);
                pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);
                continue;
            }
            #if (BREAKDOWN_EXP)
                rp->swap_out_object_record();
            #endif
        }
    }

}

void Evicting::evict_cold_slab(Slab *slab, Slab *remote_slab, uint64_t remote_slab_id) {
    // Set E bit to every RemotablePointer in the slab
    auto size_class = slab->get_size_class();
    auto object_num = size_map.get_object_num_per_slab(size_class);
    std::vector<safe::RemotablePointer*> rps;
    std::vector<uint64_t> e_pointer_contents; // Pointer contents with E bit set
    rps.resize(object_num);
    e_pointer_contents.resize(object_num);

    for (int i = 0; i < object_num; i++) {
        // Get RemotablePointer from reverse_pointer_map
        pthread_spin_lock(&safe::reverse_pointer_map_lock);
        void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + i * size_map.class_to_size(size_class));
        auto it = safe::reverse_pointer_map.find(obj_addr);
        if (it == safe::reverse_pointer_map.end()) {
            common::debug("Object num per slab: %d", object_num);
            common::debug("Slot : %d", slab->test_slot(i));
            DEBUG_PANIC("Failed to find RemotablePointer in reverse_pointer_map");
            pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            continue;
        }
        pthread_spin_unlock(&safe::reverse_pointer_map_lock);
        auto rp = it->second;
        rps[i] = rp;

        // Set E bit
        while (true) {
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
            e_pointer_contents[i] = new_pointer_content;
            break;
        }
    }
    // Evict cold slab to remote node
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
    wr.wr_id = net::tl_net_res->next_wr_id++;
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

    // Update RemotablePointers to remote slab
    for (int i = 0; i < object_num; i++) {
        // Set remote_reverse_pointer_map before setting RemotablePointer
        auto rp = rps[i];
        auto key = (remote_slab_id << 13) | i;
        pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
        safe::remote_reverse_pointer_map[key] = rp;
        pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);

        // Set reverse_pointer_map
        void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + i * size_map.class_to_size(size_class));
        pthread_spin_lock(&safe::reverse_pointer_map_lock);
        safe::reverse_pointer_map.erase(obj_addr);
        pthread_spin_unlock(&safe::reverse_pointer_map_lock);

        uint64_t r_pointer_content = 0;
        // Set the object slot to the slab id.
        r_pointer_content = safe::RemotablePointer::set_slab_id(r_pointer_content, remote_slab_id);
        // Set the object slot to the object slot.
        r_pointer_content = safe::RemotablePointer::set_object_slot(r_pointer_content, i);
        auto res = rp->cas_pointer(e_pointer_contents[i], r_pointer_content);
        if (!res) {
            common::debug("Accessing during evicting");
            remote_slab->clear_slot(i);
            pthread_spin_lock(&safe::remote_reverse_pointer_map_lock);
            safe::remote_reverse_pointer_map.erase(key);
            pthread_spin_unlock(&safe::remote_reverse_pointer_map_lock);
            // void *obj_addr = reinterpret_cast<void*>((uint64_t)slab->get_start_addr() + i * size_map.class_to_size(size_class));
            // pthread_spin_lock(&safe::reverse_pointer_map_lock);
            // auto it = safe::reverse_pointer_map.find(obj_addr);
            // if (it != safe::reverse_pointer_map.end()) {
            //     DEBUG_PANIC("Failed to find RemotablePointer in reverse_pointer_map");
            // }
            // pthread_spin_unlock(&safe::reverse_pointer_map_lock);
            continue;
        }
    }
}


}