#include "mn/mn_runtime.hh"
#include "common/debug_info.hh"
#include "net/net_resource.hh"
#include "net/rc.hh"

MNReply task_execute(MNTask task) {
    switch (task.task_type) {
        case MNTaskType::RegisterMemory:
            common::info("RegisterMemory: %lu", task.register_memory_size);
            break;
        case MNTaskType::QPConnect:
            // TODO: Connect QPs with first_rc
            common::info("QPConnect: qp_num: %u, lid: %u, gid: %u", task.info.qp_num, task.info.lid, task.info.gid);
            break;
        case MNTaskType::Exit:
            common::info("Exit");
            break;
        default:
            common::error("Unknown task type");
            break;
    }
    return MNReply{MNTaskType::Empty, 0};
}


int main() {
	common::info("Start MN runtime");
    // TODO: PageHeap Init

    if (net::GlobalNetResource::g_init() != 0) {
        common::error("Failed to initialize RDMA (g_init)");
        return -1;
    }

    // First sockect connection
    net::tl_net_res = new net::ThreadLocalNetResource();
    net::ReliableConnection first_rc(net::g_net_res->send_wr_depth,
        net::g_net_res->recv_wr_depth, net::g_net_res->sge_num,
        net::g_net_res->sge_num, net::g_net_res->get_pd(),
        net::tl_net_res->send_cq, net::tl_net_res->recv_cq, "");

    // Add a recv request
    ibv_sge recv_sge;
    ibv_recv_wr recv_wr, *bad_recv_wr = nullptr;

    memset(&recv_sge, 0, sizeof(recv_sge));
    memset(&recv_wr, 0, sizeof(recv_wr));

    recv_sge.addr = (uintptr_t)first_rc.get_recv_buf();
    recv_sge.length = first_rc.get_buffer_size();
    recv_sge.lkey = first_rc.get_recv_mr()->lkey;

    recv_wr.wr_id = net::tl_net_res->next_wr_id++;
    recv_wr.sg_list = &recv_sge;
    recv_wr.num_sge = 1;

    if (ibv_post_recv(first_rc.get_qp(), &recv_wr, &bad_recv_wr)) {
        std::cerr << "Failed to post receive request" << std::endl;
        std::exit(1);
    }

    while (true) {
        // Poll for completion
        ibv_wc wc;
        while(ibv_poll_cq(net::tl_net_res->recv_cq, 1, &wc) == 0);
        if (wc.status != IBV_WC_SUCCESS) {
            std::cerr << "Failed to receive message, wc status: " << ibv_wc_status_str(wc.status) << std::endl;
            std::exit(1);
        }

        if (wc.opcode != IBV_WC_RECV) {
            std::cerr << "Unexpected opcode" << std::endl;
            std::exit(1);
        }

        // TODO: change rc based on wc
        net::ReliableConnection *cur_rc = nullptr;
        // Add a recv request
        ibv_sge recv_sge;
        ibv_recv_wr recv_wr, *bad_recv_wr = nullptr;

        memset(&recv_sge, 0, sizeof(recv_sge));
        memset(&recv_wr, 0, sizeof(recv_wr));

        recv_sge.addr = (uintptr_t)cur_rc->get_recv_buf();
        recv_sge.length = cur_rc->get_buffer_size();
        recv_sge.lkey = cur_rc->get_recv_mr()->lkey;

        recv_wr.wr_id = net::tl_net_res->next_wr_id++;
        recv_wr.sg_list = &recv_sge;
        recv_wr.num_sge = 1;

        if (ibv_post_recv(cur_rc->get_qp(), &recv_wr, &bad_recv_wr)) {
            std::cerr << "Failed to post receive request" << std::endl;
            std::exit(1);
        }

        // Convert the received data to struct MNTask
        MNTask task = *(MNTask *)cur_rc->get_recv_buf();
        auto reply = task_execute(task);
        if (reply.task_type == MNTaskType::Empty) {
            continue;
        }

        // Send a reply
        memcpy(cur_rc->get_send_buf(), &reply, sizeof(MNReply));
        ibv_sge send_sge;
        ibv_send_wr send_wr, *bad_send_wr = nullptr;

        memset(&send_sge, 0, sizeof(send_sge));
        memset(&send_wr, 0, sizeof(send_wr));

        send_sge.addr = (uintptr_t)cur_rc->get_send_buf();
        send_sge.length = cur_rc->get_buffer_size();
        send_sge.lkey = cur_rc->get_send_mr()->lkey;

        send_wr.wr_id = net::tl_net_res->next_wr_id++;
        send_wr.sg_list = &send_sge;
        send_wr.num_sge = 1;
        send_wr.opcode = IBV_WR_SEND;
        send_wr.send_flags = IBV_SEND_SIGNALED;

        if (ibv_post_send(cur_rc->get_qp(), &send_wr, &bad_send_wr)) {
            std::cerr << "Failed to post send request" << std::endl;
            std::exit(1);
        }

        // Poll for completion
        while(ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc) == 0);
        if (wc.status != IBV_WC_SUCCESS) {
            std::cerr << "Failed to send message" << std::endl;
            std::exit(1);
        }

        if (wc.opcode != IBV_WC_SEND) {
            std::cerr << "Unexpected opcode" << std::endl;
            std::exit(1);
        }
    }


    return 0;
}
