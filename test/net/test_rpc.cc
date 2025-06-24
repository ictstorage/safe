#include <cstring>
#include <infiniband/verbs.h>
#include <iostream>
#include <thread>
#include <unistd.h>
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/slab.hh"
#include "mn/mn_runtime.hh"
#include "net/net_resource.hh"
#include "net/rc.hh"
#include "swap/ec_stripe.hh"

void calc_delta_remote_rpc(mm::Slab *valid_slab, mm::Slab *hole_slab, int delta_num) {
    DEBUG_ASSERT(valid_slab != nullptr && hole_slab != nullptr, "Valid slab and hole slab should not be null");
    DEBUG_ASSERT(delta_num == ec::ec_p, "Delta number should be equal to ec::ec_p");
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
        .valid_slab_addr = (uint64_t)valid_slab->get_start_addr(),
        .hole_slab_addr = (uint64_t)hole_slab->get_start_addr(),
    };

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
}

int main(int argc, char **argv) {
    // Initialize RDMA
    if (net::GlobalNetResource::g_init() != 0) {
        std::cerr << "Failed to initialize RDMA (g_init)" << std::endl;
        return -1;
    }
    net::tl_net_res = new net::ThreadLocalNetResource();
    // Setup RC to remote nodes
    for (int i = 0; i < net::g_net_res->remote_ips.size(); i++) {
        common::debug("Creating RC for remote node %d: %s", i, net::g_net_res->remote_ips[i].c_str());
        if (net::g_net_res->first_connection[i] != nullptr) {
            net::ReliableConnection *existing_rc = const_cast<net::ReliableConnection *>(net::g_net_res->first_connection[i]);
            net::ReliableConnection *rc = new net::ReliableConnection(net::g_net_res->send_wr_depth,
                net::g_net_res->recv_wr_depth, net::g_net_res->sge_num, net::g_net_res->sge_num,
                net::g_net_res->get_pd(), net::tl_net_res->send_cq, net::tl_net_res->recv_cq, existing_rc);
            DEBUG_ASSERT(rc != nullptr, "Failed to create ReliableConnection");
            net::tl_net_res->rcs.push_back(rc);
        } else {
            net::ReliableConnection *rc = new net::ReliableConnection(net::g_net_res->send_wr_depth,
                net::g_net_res->recv_wr_depth, net::g_net_res->sge_num, net::g_net_res->sge_num,
                net::g_net_res->get_pd(), net::tl_net_res->send_cq, net::tl_net_res->recv_cq, net::g_net_res->remote_ips[i]);
            net::tl_net_res->rcs.push_back(rc);
            DEBUG_ASSERT(net::g_net_res->first_connection[i] != nullptr, "First connection should be created now");
        }
    }
    std::cout << "RDMA initialized successfully." << std::endl;


    mm::Slab v_slab(0, 0, 0, 0, 1);
    mm::Slab h_slab(0, 0, 0, 0, 1);
    calc_delta_remote_rpc(&v_slab, &h_slab, ec::ec_p);

    // Cleanup RDMA resources
    net::GlobalNetResource::g_destroy();
    std::cout << "RDMA destroyed successfully." << std::endl;

    return 0;
}