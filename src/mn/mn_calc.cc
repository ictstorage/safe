#include "mn/mn_calc.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mn/mn_runtime.hh"
#include "net/net_resource.hh"
#include "swap/ec_stripe.hh"
#include "isa-l/gf_vect_mul.h"
#include <cstdint>
#include <cstring>
#include <queue>
#include <vector>

void mn_calc_init() {
    ec::ec_init();
}

void mn_merge(mm::MergeRPC merge_rpc) {
    int idx_main = 0, idx_frag = 0;
    int parity_idx = 0;
    uint64_t delta_buffer[ec::ec_p];
    uint64_t delta_buffer_lkey[ec::ec_p];
    for (int i = 0; i < ec::ec_p; i++) {
        delta_buffer[i] = merge_rpc.buffers[i];
        delta_buffer_lkey[i] = merge_rpc.lkey[i];
    }
    while (idx_frag < merge_rpc.object_num_per_slab) {
        if (idx_main >= merge_rpc.object_num_per_slab) {
            auto cur_frag_slot_2 = merge_rpc.bitmap_frag[idx_frag / 64] & (1ULL << (idx_frag % 64));
            DEBUG_ASSERT(cur_frag_slot_2 == 0, "Slot should be 0");
            idx_frag++;
            continue;
        }

        auto cur_main_slot = merge_rpc.bitmap_main[idx_main / 64] & (1ULL << (idx_main % 64));
        auto cur_frag_slot = merge_rpc.bitmap_frag[idx_frag / 64] & (1ULL << (idx_frag % 64));
        if (cur_main_slot) {
            // This slot is occupied in slab1, move to next slot
            idx_main++;
        } else if (!cur_frag_slot) {
            // This slot is empty in both slabs, move to next slot
            idx_frag++;
        } else {
            // This slot is occupied in slab2, move the object to slab1
            auto obj_addr_main = (char *)(merge_rpc.main_start) + idx_main * merge_rpc.object_size;
            auto obj_addr_frag = (char *)(merge_rpc.frag_start) + idx_frag * merge_rpc.object_size;
            // Calculate xor
            auto xor_addr = delta_buffer[0] + parity_idx * merge_rpc.object_size;
            parity_idx ++;
            for (int i = 0; i < merge_rpc.object_size; i++) {
                // Assuming the slabs are of the same size, calculate delta data
                ((uint8_t *)xor_addr)[i] = ((uint8_t *)obj_addr_main)[i] ^ ((uint8_t *)obj_addr_frag)[i];
            }
            for (int i = ec::ec_p - 1; i >= 0; i --) {
                unsigned char coef = ec::encode_matrix[i * ec::ec_k];
                unsigned char *tbl_ij = ec::g_tbls + (i * ec::ec_k) * 32;
                // tmp = coef * delta
                gf_vect_mul(merge_rpc.object_size, tbl_ij, (void *)xor_addr, (void *)(delta_buffer[i] + parity_idx * merge_rpc.object_size));
            }
            // Record the object RemotablePointer
            auto remote_ptr = *reinterpret_cast<uint64_t*>(obj_addr_frag);
            if (remote_ptr == 0) {
                // This object is empty, skip it
                idx_frag++;
                continue;
            }

            // Copy the object data from slab2 to slab1
            memcpy((void *)xor_addr, obj_addr_frag, merge_rpc.object_size);
            // common::info("%lx -> %lx, copy from %lx to %lx", old_remote_ptr, remote_ptr,obj_remote_addr_2, obj_remote_addr_1);
            // done_merge.idxs.push_back(idx_main);
            // done_merge.pointers.push_back(remote_ptr);
            idx_main++;
            idx_frag++;
        }
    }
    // Self-coding doesn't require cross-node parity update
    if (!merge_rpc.if_send_parity) {
        return;
    }
    // Update parity
    for (int i = 0; i < ec::ec_p; i++) {
        auto rc = net::mn_net_res.get_connection(i + ec::ec_k);
        auto qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = delta_buffer[i];
        sge.length = merge_rpc.object_size * parity_idx;
        sge.lkey = delta_buffer_lkey[i];

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = merge_rpc.buffer_on_parity[i];
        wr.wr.rdma.rkey = merge_rpc.rkey[i];
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            // common::error("Failed to post send request to parity node %d", parity_node_id);
            DEBUG_PANIC("Failed to post send request to parity node");
        }

        // Send DeltaSended task to parity nodes
        MNTask s_task{};
        s_task.task_type = MNTaskType::Calc;
        s_task.calc_task.type = MNCalcTaskType::DeltaSended;
        s_task.calc_task.remote_compact_info.compact_info.parity_node_old_parity_info.delta_buffer_on_parity_node.addr = merge_rpc.buffer_on_parity[i];
        memcpy(rc->get_send_buf(), &s_task, sizeof(s_task));
        ibv_sge send_sge;
        ibv_send_wr send_wr, *bad_send_wr = nullptr;

        memset(&send_sge, 0, sizeof(send_sge));
        memset(&send_wr, 0, sizeof(send_wr));

        send_sge.addr = (uintptr_t)rc->get_send_buf();
        send_sge.length = sizeof(s_task);
        send_sge.lkey = rc->get_send_mr()->lkey;

        send_wr.sg_list = &send_sge;
        send_wr.num_sge = 1;
        send_wr.opcode = IBV_WR_SEND;
        send_wr.send_flags = IBV_SEND_SIGNALED;
        if (ibv_post_send(qp, &send_wr, &bad_send_wr)) {
            common::error("Failed to post send request");
            exit(1);
        }
    }

    // Poll send completion ec::ec_p times
    ibv_wc wcs[ec::ec_p * 2];
    int poll_result;
    int complete_num = 0;
    int total = ec::ec_p * 2;
    while (complete_num < total) {
        memset(&wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, total, wcs);
        if (poll_result < 0) {
            common::error("Failed to poll send cq");
            DEBUG_PANIC("Failed to poll send cq");
        }
        complete_num += poll_result;
    }
}


void execute_mn_calc_task(const MNCalcTask &task) {
    switch (task.type) {
        case MNCalcTaskType::UpdateParity: {
            break;
        }
        case MNCalcTaskType::CalcDelta: {
            // Calculate the delta for remote memory compaction
            auto node_id = task.remote_compact_info.compact_info.data_node_calc_delta_info.node_id;
            auto block_size = task.remote_compact_info.compact_info.data_node_calc_delta_info.slab_size;
            auto hole_id = task.remote_compact_info.compact_info.data_node_calc_delta_info.hole_id;
            auto hole_num = task.remote_compact_info.compact_info.data_node_calc_delta_info.hole_num;
            DEBUG_ASSERT(node_id == net::mn_net_res.get_local_mn_id(),  "Node ID should be local MN ID");
            auto valid_slab_addr = task.remote_compact_info.compact_info.data_node_calc_delta_info.valid_slab_addr;
            auto hole_slab_addr = task.remote_compact_info.compact_info.data_node_calc_delta_info.hole_slab_addr;
            for (int i = 0; i < ec::ec_p; i++) {
                auto delta_buffer_on_data_node = task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_data_node[i];
                if (delta_buffer_on_data_node.addr == 0) {
                    common::error("Delta buffer on data node %d is not set", i);
                    continue; // Skip if no delta buffer on data node
                }
                auto delta_buffer_on_parity_node = task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_parity_node[i];
                if (delta_buffer_on_parity_node.addr == 0) {
                    continue; // Skip if no delta buffer on parity node
                }
                // valid xor hole = delta
                for (int j = 0; j < block_size; j++) {
                    // Assuming the slabs are of the same size, calculate delta data
                    ((uint8_t *)delta_buffer_on_data_node.addr)[j] = ((uint8_t *)valid_slab_addr)[j] ^ ((uint8_t *)hole_slab_addr)[j];
                }
                unsigned char coef = ec::encode_matrix[i * ec::ec_k + node_id];
                unsigned char *tbl_ij = ec::g_tbls + (i * ec::ec_k + node_id) * 32;
                // tmp = coef * delta
                gf_vect_mul(block_size, tbl_ij, (void *)delta_buffer_on_data_node.addr, (void *)delta_buffer_on_data_node.addr);
            }
            // Send two RDMA write requests to parity nodes
            for (int i = 0; i < ec::ec_p; i++) {
                auto rc = net::mn_net_res.get_connection(task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_parity_node[i].node_id);
                DEBUG_ASSERT(rc != nullptr, "Remote connection should not be null");
                uint64_t local_buffer =  task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_data_node[i].addr;
                uint64_t remote_buffer = task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_parity_node[i].addr;
                uint64_t lkey = task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_data_node[i].lkey;
                uint64_t rkey = task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_parity_node[i].rkey;
                uint64_t parity_slab_addr = task.remote_compact_info.compact_info.data_node_calc_delta_info.parity_slab_addr_on_parity_node[i];
                int block_size = task.remote_compact_info.compact_info.data_node_calc_delta_info.slab_size;
                int parity_node_id = task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_parity_node[i].node_id;
                auto qp = rc->get_qp();
                ibv_sge sge;
                memset(&sge, 0, sizeof(sge));
                sge.addr = local_buffer;
                sge.length = block_size;
                sge.lkey = lkey;

                ibv_send_wr wr;
                memset(&wr, 0, sizeof(wr));
                wr.sg_list = &sge;
                wr.num_sge = 1;
                wr.opcode = IBV_WR_RDMA_WRITE;
                wr.send_flags = IBV_SEND_SIGNALED;
                wr.wr.rdma.remote_addr = remote_buffer;
                wr.wr.rdma.rkey = rkey;
                ibv_send_wr *bad_wr = nullptr;
                if (ibv_post_send(qp, &wr, &bad_wr)) {
                    common::error("Failed to post send request to parity node %d", parity_node_id);
                    DEBUG_PANIC("Failed to post send request to parity node");
                }
                // Send DeltaSended task to parity nodes
                MNTask s_task{};
                s_task.task_type = MNTaskType::Calc;
                s_task.calc_task.type = MNCalcTaskType::DeltaSended;
                s_task.calc_task.remote_compact_info.compact_info.parity_node_old_parity_info = {
                    .node_id = parity_node_id,
                    .slab_size = block_size,
                    .parity_slab_addr = parity_slab_addr,
                    .hole_id = hole_id,
                    .hole_num = hole_num,
                };
                s_task.calc_task.remote_compact_info.compact_info.parity_node_old_parity_info.delta_buffer_on_parity_node = {
                    .node_id = parity_node_id,
                    .addr = remote_buffer,
                    .rkey = rkey,
                };
                memcpy(rc->get_send_buf(), &s_task, sizeof(s_task));
                ibv_sge send_sge;
                ibv_send_wr send_wr, *bad_send_wr = nullptr;

                memset(&send_sge, 0, sizeof(send_sge));
                memset(&send_wr, 0, sizeof(send_wr));

                send_sge.addr = (uintptr_t)rc->get_send_buf();
                send_sge.length = sizeof(s_task);
                send_sge.lkey = rc->get_send_mr()->lkey;

                send_wr.sg_list = &send_sge;
                send_wr.num_sge = 1;
                send_wr.opcode = IBV_WR_SEND;
                send_wr.send_flags = IBV_SEND_SIGNALED;
                if (ibv_post_send(qp, &send_wr, &bad_send_wr)) {
                    common::error("Failed to post send request");
                    exit(1);
                }
            }

            // Poll send completion ec::ec_p times
            ibv_wc wcs[ec::ec_p * 2];
            int poll_result;
            int complete_num = 0;
            while (complete_num < ec::ec_p * 2) {
                memset(&wcs, 0, sizeof(wcs));
                poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_p * 2, wcs);
                if (poll_result < 0) {
                    common::error("Failed to poll send cq");
                    DEBUG_PANIC("Failed to poll send cq");
                }
                complete_num += poll_result;
            }
            break;
        }
        case MNCalcTaskType::DeltaSended: {
            // Handle the case where delta is sent to parity nodes
            auto hole_id = task.remote_compact_info.compact_info.parity_node_old_parity_info.hole_id;
            // Do Update Parity
            auto parity_addr = task.remote_compact_info.compact_info.parity_node_old_parity_info.parity_slab_addr;
            auto delta_buffer_addr = task.remote_compact_info.compact_info.parity_node_old_parity_info.delta_buffer_on_parity_node.addr;
            auto block_size = task.remote_compact_info.compact_info.parity_node_old_parity_info.slab_size;
            // common::info("DeltaSended task received, hole_id: %d, parity_addr: %p, delta_buffer_addr: %p, block_size: %d",
            //                 hole_id, (void *)parity_addr, (void *)delta_buffer_addr, block_size);
            // Do XOR
            for (int i = 0; i < block_size; i++) {
                *(char *)(delta_buffer_addr + i) ^= *(char *)(delta_buffer_addr + i);
            }
            break;
        }
        case MNCalcTaskType::EmptyCalc:
            break;
        default:
            common::error("Unknown MNCalcTask type");
            break;
    }
}