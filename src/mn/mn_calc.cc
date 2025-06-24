#include "mn/mn_calc.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "net/net_resource.hh"
#include "swap/ec_stripe.hh"
#include "isa-l/gf_vect_mul.h"
#include <cstdint>
#include <cstring>
#include <queue>

void mn_calc_init() {
    ec::ec_init();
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
                for (int i = 0; i < block_size; i++) {
                    // Assuming the slabs are of the same size, calculate delta data
                    ((uint8_t *)delta_buffer_on_data_node.addr)[i] = ((uint8_t *)valid_slab_addr)[i] ^ ((uint8_t *)hole_slab_addr)[i];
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
            }

            // Poll send completion ec::ec_p times
            ibv_wc wcs[ec::ec_p];
            int poll_result;
            int complete_num = 0;
            while (complete_num < ec::ec_p) {
                memset(&wcs, 0, sizeof(wcs));
                poll_result = ibv_poll_cq(net::tl_net_res->send_cq, ec::ec_p, wcs);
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
            break;
        }
        case MNCalcTaskType::EmptyCalc:
            break;
        default:
            common::error("Unknown MNCalcTask type");
            break;
    }
}