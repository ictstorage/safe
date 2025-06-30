#include "mm/rm_cmpc.hh"
#include "api/api.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "mm/sizemap.hh"
#include "mm/mm.hh"
#include "mn/mn_calc.hh"
#include "mn/mn_runtime.hh"
#include "net/net_resource.hh"
#include "swap/ec_stripe.hh"
#include <cstdint>
#include <cstring>
#include <isa-l/gf_vect_mul.h>
#include <vector>

namespace mm {

/* Global variables */
volatile int remote_memory_compaction_stop = 0; // Flag to stop remote memory compaction thread
std::atomic<uint64_t> remote_memory_compaction_amount{0};
uint64_t get_remote_memory_compaction_amount() {
    return remote_memory_compaction_amount.load();
}

/* Thread local variables */
thread_local RemoteMemoryCompaction *remote_memory_compaction_instance = nullptr;
thread_local int buffer_num = 0; // for debugging, to track buffer usage


RemoteMemoryCompaction::RemoteMemoryCompaction(PageHeap **remote_pageheaps) {
    DEBUG_ASSERT(remote_pageheaps, "Remote page heaps should not be null");
    for (int i = 0; i < ec::ec_m; i++) {
	    DEBUG_ASSERT(remote_pageheaps[i], "Remote page heap should not be null");
        remote_pageheaps_.push_back(remote_pageheaps[i]);
    }
    for (int i = 0; i < max_buffer_slabs_; i ++) {
        auto page_num = mm::size_map.class_to_pages(mm::size_map.get_size_class_num() - 1);
        auto slab = l_pageheap->allocate_slab(page_num);
        if (slab == nullptr) {
            common::error("Failed to allocate slab for remote memory compaction buffer");
            DEBUG_PANIC("Failed to allocate slab for remote memory compaction buffer");
            exit(1);
        }
        buffer_slabs.push(slab);
        buffer_num++;
    }

    for (int i = 0; i < ec::ec_m; i++) {
        for (int j = 0; j < ec::ec_p; j++) {
            remote_buffer[i][j] = remote_pageheaps_[i]->allocate_slab(256);
        }
    }
}
RemoteMemoryCompaction::~RemoteMemoryCompaction() {
}

void RemoteMemoryCompaction::terminate() {
    remote_memory_compaction_stop = 1;
}

void RemoteMemoryCompaction::remote_memory_compaction_execute(PageHeap **remote_pageheaps) {
    safe::safe_mutator_register(1);
    remote_memory_compaction_instance = new RemoteMemoryCompaction(remote_pageheaps);
    int size_class_num = mm::size_map.get_size_class_num();
    while (true) {
        for (int i = 0; i < size_class_num; i++) {
            if (remote_memory_compaction_stop) {
                return;
            }
            (void)remote_memory_compaction_instance->remote_memory_compact(i);
        }
    }
}

void RemoteMemoryCompaction::release_stripe_directly(ec::SlabStripe *stripe) {
    // Assert that the stripe is empty
    DEBUG_ASSERT(stripe, "Stripe should not be null");
    DEBUG_ASSERT(stripe->get_holes() == 0, "Stripe should be empty before releasing");
    for (int i = 0; i < ec::ec_m; i++) {
        auto slab = stripe->get_slab(i);
        DEBUG_ASSERT(slab != nullptr, "Slab should not be null in stripe");
        // Release the slab directly
        int node_id = slab->get_node_id();
        DEBUG_ASSERT(node_id >= 0 && node_id < ec::ec_m, "Node ID should be valid");
        remote_pageheaps_[node_id]->release_slab(slab);
        remote_memory_compaction_amount += slab->get_num_pages() * mm::page_size_;
    }
    delete stripe; // Delete the stripe object
}

void post_recv_from_parity(int *parity_nodes_id) {
    for (int i = 0; i < ec::ec_p; i ++) {
        auto rc = net::tl_net_res->rcs[parity_nodes_id[i]];
        auto qp = rc->get_qp();
        ibv_sge recv_sge;
        ibv_recv_wr recv_wr, *bad_recv_wr = nullptr;

        memset(&recv_sge, 0, sizeof(recv_sge));
        memset(&recv_wr, 0, sizeof(recv_wr));

        recv_sge.addr = (uintptr_t)rc->get_recv_buf();
        recv_sge.length = rc->get_buffer_size();
        recv_sge.lkey = rc->get_recv_mr()->lkey;

        recv_wr.wr_id = net::tl_net_res->next_wr_id++;
        recv_wr.sg_list = &recv_sge;
        recv_wr.num_sge = 1;

        if (ibv_post_recv(qp, &recv_wr, &bad_recv_wr)) {
            common::error("Failed to post receive request");
            exit(1);
        }
    }

}

CalcDeltaContext RemoteMemoryCompaction::calc_delta_remote_rpc(Slab *valid_slab, Slab *hole_slab, Slab **parity_slabs, int parity_num, int hole_id, int hole_num) {
    DEBUG_ASSERT(valid_slab != nullptr && hole_slab != nullptr, "Valid slab and hole slab should not be null");
    DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
    DEBUG_ASSERT(parity_num == ec::ec_p, "Delta number should be equal to ec::ec_p");
    // RPC struct
    MNTask mn_task{};
    mn_task.task_type = MNTaskType::Calc;
    auto &task = mn_task.calc_task;
    task.type = MNCalcTaskType::CalcDelta;
    int node_id = valid_slab->get_node_id();
    int slab_size = valid_slab->get_num_pages() * mm::page_size_;
    DEBUG_ASSERT(node_id == hole_slab->get_node_id(), "Valid slab and hole slab should be on the same node");
    task.remote_compact_info.compact_info.data_node_calc_delta_info = {
        .node_id = node_id,
        .slab_size = slab_size,
        .hole_id = hole_id,
        .hole_num = hole_num,
        // Addresses of valid slab and hole slab
        .valid_slab_addr = (uint64_t)valid_slab->get_start_addr(),
        .hole_slab_addr = (uint64_t)hole_slab->get_start_addr(),
    };
    // alloc remote delta buffer
    CalcDeltaContext rmc_context;
    DeltaBufferOnDataNode delta_buffer[parity_num];
    DeltaBufferOnParityNode parity_buffer[parity_num];
    for (int i = 0; i < parity_num; i++) {
        delta_buffer[i].node_id = node_id;
        parity_buffer[i].node_id = i + ec::ec_k;
        delta_buffer[i].addr = (uint64_t)remote_buffer[node_id][i]->get_start_addr();
        DEBUG_ASSERT(delta_buffer[i].addr, "Delta Buffer not nullptr");
        delta_buffer[i].lkey = remote_buffer[node_id][i]->lkey;
        parity_buffer[i].addr = (uint64_t)remote_buffer[i + ec::ec_k][i]->get_start_addr();
        parity_buffer[i].rkey = remote_buffer[i + ec::ec_k][i]->rkey;
        DEBUG_ASSERT(parity_buffer[i].addr, "Parity Buffer not nullptr");
        rmc_context.remote_delta_buffer[i] = delta_buffer[i];
        rmc_context.remote_parity_buffer[i] = parity_buffer[i];
        task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_data_node[i] = delta_buffer[i];
        task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_parity_node[i] = parity_buffer[i];
        task.remote_compact_info.compact_info.data_node_calc_delta_info.parity_slab_addr_on_parity_node[i] = (uint64_t)parity_slabs[i]->get_start_addr();
    }

    // Send RPC request to remote node
    auto rc = net::tl_net_res->rcs[node_id];
    auto qp = rc->get_qp();
    memcpy(rc->get_send_buf(), &mn_task, sizeof(mn_task));
    ibv_sge send_sge;
    ibv_send_wr send_wr, *bad_send_wr = nullptr;

    memset(&send_sge, 0, sizeof(send_sge));
    memset(&send_wr, 0, sizeof(send_wr));

    send_sge.addr = (uintptr_t)rc->get_send_buf();
    send_sge.length = sizeof(task);
    send_sge.lkey = rc->get_send_mr()->lkey;

    send_wr.wr_id = net::tl_net_res->next_wr_id++;
    send_wr.sg_list = &send_sge;
    send_wr.num_sge = 1;
    send_wr.opcode = IBV_WR_SEND;
    send_wr.send_flags = IBV_SEND_SIGNALED;

    if (ibv_post_send(qp, &send_wr, &bad_send_wr)) {
        common::error("Failed to post send request");
        exit(1);
    }

    // Poll send cq for completion
    ibv_wc wc;
    while (ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc) == 0);
    if (wc.status != IBV_WC_SUCCESS) {
        common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wc.status));
        exit(1);
    }

    if (wc.opcode != IBV_WC_SEND) {
        common::error("Unexpected opcode %d", wc.opcode);
        DEBUG_PANIC("Unexpected opcode");
    }
    return rmc_context;
}

void ReleaseRMCContext(CalcDeltaContext &rmc_context) {
    // Release the remote delta buffer and parity buffer
    for (int i = 0; i < ec::ec_p; i++) {
        if (rmc_context.remote_delta_buffer[i].addr != 0) {
            // TODO: Release the remote delta buffer
        }
    }
}


void RemoteMemoryCompaction::calc_delta_local(Slab *valid_slab, Slab *hole_slab, void *delta_buffer) {
    // Get two slabs from buffer slabs and RMA remote slab data to buffer slab
    DEBUG_ASSERT(valid_slab != nullptr && hole_slab != nullptr, "Valid slab and hole slab should not be null");
    DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
    auto valid_buffer = buffer_slabs.front();
    buffer_slabs.pop();
    buffer_num --;
    if (buffer_slabs.empty()) {
        common::error("Buffer slabs size: %d, should not be empty", buffer_num);
        common::error("Buffer slabs size: %d, should not be empty", buffer_slabs.size());
    }
    DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
    auto hole_buffer = buffer_slabs.front();
    buffer_slabs.pop();
    buffer_num --;

    int block_size = valid_slab->get_num_pages() * mm::page_size_;

    // RMA valid slab data to valid buffer slab
    ibv_qp *qp = net::tl_net_res->rcs[valid_slab->get_node_id()]->get_qp();
    ibv_sge sge;
    memset(&sge, 0, sizeof(sge));
    sge.addr = (uint64_t)valid_buffer->get_start_addr();
    sge.length = block_size;
    sge.lkey = valid_buffer->lkey;

    ibv_send_wr wr;
    memset(&wr, 0, sizeof(wr));
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.opcode = IBV_WR_RDMA_READ;
    wr.send_flags = IBV_SEND_SIGNALED;
    wr.wr.rdma.remote_addr = (uint64_t)valid_slab->get_start_addr();
    wr.wr.rdma.rkey = valid_slab->rkey;
    ibv_send_wr *bad_wr = nullptr;
    if (ibv_post_send(qp, &wr, &bad_wr)) {
        common::error("Failed to post send request for valid slab");
        DEBUG_PANIC("Failed to post send request for valid slab");
        return;
    }

    // RMA hole slab data to hole buffer slab
    qp = net::tl_net_res->rcs[hole_slab->get_node_id()]->get_qp();
    memset(&sge, 0, sizeof(sge));
    sge.addr = (uint64_t)hole_buffer->get_start_addr();
    sge.length = block_size;
    sge.lkey = hole_buffer->lkey;

    memset(&wr, 0, sizeof(wr));
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.opcode = IBV_WR_RDMA_READ;
    wr.send_flags = IBV_SEND_SIGNALED;
    wr.wr.rdma.remote_addr = (uint64_t)hole_slab->get_start_addr();
    wr.wr.rdma.rkey = hole_slab->rkey;
    if (ibv_post_send(qp, &wr, &bad_wr)) {
        common::error("Failed to post send request for valid slab");
        DEBUG_PANIC("Failed to post send request for valid slab");
        return;
    }

    // Poll send cq for completion
    ibv_wc wcs[2];
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < 2) {
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 2, wcs);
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
    }

    // Calculate delta data between valid slab and hole slab
    DEBUG_ASSERT(delta_buffer != nullptr, "Delta buffer should not be null");
    for (int i = 0; i < block_size; i++) {
        // Assuming the slabs are of the same size, calculate delta data
        ((uint8_t *)delta_buffer)[i] = ((uint8_t *)valid_buffer->get_start_addr())[i] ^ ((uint8_t *)hole_buffer->get_start_addr())[i];
    }

    // Push the buffer slabs back to the queue
    buffer_slabs.push(valid_buffer);
    buffer_slabs.push(hole_buffer);
    buffer_num += 2; // Increase buffer usage count for debugging
}

// 0 for read, 1 for write
void rma_parity(Slab **parity_slabs, Slab **local_buffer, int slab_num, int read_or_write) {
    if (read_or_write != 0 && read_or_write != 1) {
        common::error("Invalid read_or_write value, should be 0 or 1");
        DEBUG_PANIC("Invalid read_or_write value, should be 0 or 1");
        return;
    }
    // Send slab_num RDMA read requests to remote nodes
    for (int i = 0; i < slab_num; i++) {
        ibv_qp *qp = net::tl_net_res->rcs[parity_slabs[i]->get_node_id()]->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uint64_t)local_buffer[i]->get_start_addr();
        sge.length = parity_slabs[i]->get_num_pages() * mm::page_size_;
        sge.lkey = local_buffer[i]->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        if (read_or_write == 0) {
            wr.opcode = IBV_WR_RDMA_READ; // Read parity slab
        } else {
            wr.opcode = IBV_WR_RDMA_WRITE; // Write parity slab
        }
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)parity_slabs[i]->get_start_addr();
        wr.wr.rdma.rkey = parity_slabs[i]->rkey;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            common::error("Failed to post send request for valid slab");
            DEBUG_PANIC("Failed to post send request for valid slab");
            return;
        }
    }

    // Poll send cq for completion
    ibv_wc wcs[slab_num];
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < slab_num) {
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, slab_num, wcs);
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
    }
}

uint64_t RemoteMemoryCompaction::remote_memory_compact(int size_class) {
    // Step 0: Lock using size_class stripe list, switch to stand-by stripe list
    if(!ec::slab_stripe_lists_->lock_current_size_class(size_class)) {
        return 0; // Return 0 if failed to lock
    }
    // Batch remove all empty stripes in the current size class
    uint64_t amount_ = 0;
    std::vector<ec::SlabStripe *> empty_stripes;
    ec::slab_stripe_lists_->batch_remove_empty_stripes(size_class, empty_stripes);
    for (auto stripe : empty_stripes) {
        DEBUG_ASSERT(stripe != nullptr, "Stripe should not be null");
        release_stripe_directly(stripe);
        amount_ += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
    }

    // Use a limit for compact to aviod GC one size class forever
    while (remote_memory_compaction_stop == 0) {
        // Step 1: Get compactable stripes
        ec::SlabStripe *stripes[2] = {nullptr, nullptr};
        auto find_res = ec::slab_stripe_lists_->find_two_meshable_stripes(size_class, &stripes[0], &stripes[1]);
        if (find_res == ec::FIND_MESHABLE_STRIPE_FAILED) {
            // No more meshable stripes, break the loop
            break;
        } else if (find_res == ec::FIND_EMPTY_STRIPE) {
            // Release slabs in stripes directly
            for (auto stripe : stripes) {
                if (stripe != nullptr) {
                    // Release the stripe directly
                    release_stripe_directly(stripe);
                    amount_ += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
                }
            }
            DEBUG_ASSERT(buffer_num == max_buffer_slabs_, "Buffer slabs should be full after compaction");
            DEBUG_ASSERT(buffer_slabs.size() == max_buffer_slabs_, "Buffer slabs should be full after compaction");
            continue;
        }
        // common::info("Found two meshable stripes, stripe1: %lu, hole1: %d, stripe2: %lu, hole2: %d",
        //                 stripes[0]->get_stripe_id(),
        //                 stripes[0]->get_holes(),
        //                 stripes[1]->get_stripe_id(),
        //                 stripes[1]->get_holes());
        DEBUG_ASSERT(find_res == ec::FIND_MESHABLE_STRIPE_SUCCESS, "Find meshable stripe should be successful");
        uint8_t holes[2] = {stripes[0]->get_holes(), stripes[1]->get_holes()};
        int holes_num[2] = {ec::ec_k - __builtin_popcount(holes[0]), ec::ec_k - __builtin_popcount(holes[1])};
        if (holes[0] + holes[1] != ec::stripe_holes_mask) {
            // May be one slabs in stripe be swapped in
            // common::info("Holes in stripes are not 1111, holes: %d, %d", holes[0], holes[1]);
        }
        // Use stripe with less holes as main stripe
        // We will calculate the delta between the holes on main stripe and valid data on other stripe
        int main_stripe = (holes_num[0] < holes_num[1]) ? 0 : 1;

        // Step 2: Get delta data
        int delta_num = 0;
        Slab *valid_slabs[ec::ec_m];
        Slab *hole_slabs[ec::ec_m];
        if (rpc_compact) {
            int hole_id = 0;
            int hole_num = 0;
            for (int i = 0; i < ec::ec_k; i++) {
                if (!(holes[main_stripe] & (1 << i))) {
                    hole_num ++;
                }
            }
            Slab *parity_slabs[ec::ec_p];
            for (int i = 0; i < ec::ec_p; i++) {
                parity_slabs[i] = stripes[main_stripe]->get_slab(i + ec::ec_k);
                DEBUG_ASSERT(parity_slabs[i] != nullptr, "Parity slab should not be null");
            }
            for (int i = 0; i < ec::ec_k; i++) {
                auto main_slab = stripes[main_stripe]->get_slab(i);
                auto other_slab = stripes[1 - main_stripe]->get_slab(i);
                DEBUG_ASSERT(main_slab != nullptr && other_slab != nullptr, "Main slab and other slab should not be null");
                if (holes[main_stripe] & (1 << i)) {
                    valid_slabs[i] = main_slab; // This slab is not hole in main stripe, use it directly
                    hole_slabs[i] = other_slab;
                } else {
                    hole_slabs[i] = main_slab;
                    valid_slabs[i] = other_slab;
                    calc_delta_remote_rpc(valid_slabs[i], hole_slabs[i], parity_slabs, ec::ec_p, hole_id, hole_num);
                    hole_id ++;
                    delta_num++;
                }
            }
            for (int i = 0; i < ec::ec_p; i++) {
                valid_slabs[i + ec::ec_k] = stripes[main_stripe]->get_slab(i + ec::ec_k);
                hole_slabs[i + ec::ec_k] = stripes[1 - main_stripe]->get_slab(i + ec::ec_k);
            }
        } else {
            Slab *delta_buffer[ec::ec_k]; // Buffer slabs for delta data
            int delta_idx[ec::ec_k]; // Buffer slabs for delta data
            for (int i = 0; i < ec::ec_k; i++) {
                delta_buffer[i] = nullptr;
            }
            for (int i = 0; i < ec::ec_k; i++) {
                auto main_slab = stripes[main_stripe]->get_slab(i);
                auto other_slab = stripes[1 - main_stripe]->get_slab(i);
                DEBUG_ASSERT(main_slab != nullptr && other_slab != nullptr, "Main slab and other slab should not be null");
                if (holes[main_stripe] & (1 << i)) {
                    valid_slabs[i] = main_slab; // This slab is not hole in main stripe, use it directly
                    hole_slabs[i] = other_slab;
                } else {
                    hole_slabs[i] = main_slab;
                    valid_slabs[i] = other_slab;
                    // Calculate delta data between main slab and other slab
                    DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
                    delta_buffer[delta_num] = buffer_slabs.front(); // Get a buffer slab for delta data
                    delta_idx[delta_num] = i; // Store the index of the delta slab
                    buffer_slabs.pop();
                    buffer_num--;
                    calc_delta_local(other_slab, main_slab, delta_buffer[delta_num]->get_start_addr());
                    delta_num++;
                }
            }
            DEBUG_ASSERT(delta_num <= ec::ec_k / 2, "Delta number should be less than ec::ec_k / 2");
            for (int i = 0; i < ec::ec_p; i++) {
                valid_slabs[i + ec::ec_k] = stripes[main_stripe]->get_slab(i + ec::ec_k);
                hole_slabs[i + ec::ec_k] = stripes[1 - main_stripe]->get_slab(i + ec::ec_k);
            }

            // Step 3: Calculate new parity and update parity slabs
            // Read two parity slabs to local
            Slab *parity_slabs[ec::ec_p];
            Slab *parity_local_buffer[ec::ec_p];
            for (int i = 0; i < ec::ec_p; i++) {
                parity_slabs[i] = valid_slabs[i + ec::ec_k]; // Use valid slabs as parity slabs
                DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
                parity_local_buffer[i] = buffer_slabs.front(); // Get a buffer slab for parity data
                buffer_slabs.pop();
                buffer_num--;
            }
            rma_parity(parity_slabs, parity_local_buffer, ec::ec_p, 0); // Read parity slabs to local buffer
            int block_size = valid_slabs[0]->get_num_pages() * mm::page_size_;
            unsigned char *tmp = static_cast<unsigned char *>(malloc(block_size));
            for (int i = 0; i < delta_num; i++) {
                // For every delta, update parity slabs
                unsigned char coef = ec::encode_matrix[i * ec::ec_k + delta_idx[i]];
                unsigned char *tbl_ij = ec::g_tbls + (i * ec::ec_k + delta_idx[i]) * 32;
                // tmp = coef * delta
                gf_vect_mul(block_size, tbl_ij, delta_buffer[i]->get_start_addr(), tmp);
                // Parity = parity ^ tmp
                for (int j = 0; j < ec::ec_p; j++) {
                    unsigned char *parity_data = static_cast<unsigned char *>(parity_local_buffer[j]->get_start_addr());
                    for (int k = 0; k < block_size; k++) {
                        parity_data[k] ^= tmp[k];
                    }
                }
                buffer_slabs.push(delta_buffer[i]); // Push the delta buffer slab back to the queue
                buffer_num++;
            }
            free(tmp);
            // Write the updated parity data back to remote slabs
            rma_parity(parity_slabs, parity_local_buffer, ec::ec_p, 1); // Write parity slabs back to remote
            // Push the buffer slabs back to the queue
            for (int i = 0; i < ec::ec_p; i++) {
                buffer_slabs.push(parity_local_buffer[i]);
                buffer_num++;
            }
        }

        // Step 4: Update metadata in slab and stripe
        // Create a new stripe with updated slabs
        auto new_stripe = new ec::SlabStripe(ec::ec_m, valid_slabs); // Allocate new stripe
        for (int i = 0; i < ec::ec_m; i++) {
            valid_slabs[i]->set_stripe(reinterpret_cast<uint64_t *>(new_stripe));
        }
        // Recheck the holes in new stripe
        for (int i = 0; i < ec::ec_m; i++) {
            if (valid_slabs[i]->is_empty()) {
                if (i >= ec::ec_k) {
                    common::error("Valid slab %d is empty, but it is a parity slab", i);
                    DEBUG_PANIC("Valid slab should not be empty, but it is a parity slab");
                }
                // common::info("Valid slab %d is empty, corner case", i);
                new_stripe->set_stripe_holes(i);
            }
        }
        ec::slab_stripe_lists_->add_new_stripe(size_class, new_stripe);

        // Step 5: Release old slabs and old stripes
        for (int i = 0; i < ec::ec_m; i++) {
            // Release the old slab
            remote_memory_compaction_amount += hole_slabs[i]->get_num_pages() * mm::page_size_;
            remote_pageheaps_[hole_slabs[i]->get_node_id()]->release_slab(hole_slabs[i]);
            amount_ += size_map.class_to_pages(size_class) * mm::page_size_;
        }

        for (auto stripe : stripes) {
            // Release the old stripe directly
            delete stripe;
        }
        DEBUG_ASSERT(buffer_num == max_buffer_slabs_, "Buffer slabs should be full after compaction");
        DEBUG_ASSERT(buffer_slabs.size() == max_buffer_slabs_, "Buffer slabs should be full after compaction");
        if (amount_ > 512 * MiB) {
            common::info("Remote memory compaction amount: %lu bytes, size class %d", amount_, size_class);
            break;
        }
    }
    DEBUG_ASSERT(buffer_num == max_buffer_slabs_, "Buffer slabs should be full after compaction");
    DEBUG_ASSERT(buffer_slabs.size() == max_buffer_slabs_, "Buffer slabs should be full after compaction");
    ec::slab_stripe_lists_->unlock_current_size_class(size_class);
    return 0;
}
} // namespace mm
