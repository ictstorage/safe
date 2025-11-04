#include "mn/mn_runtime.hh"
#include "common/debug_info.hh"
#include "mn/mn_calc.hh"
#include "net/net_resource.hh"
#include "net/rc.hh"
#include <atomic>
#include <cstdint>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

std::vector<ibv_mr *> mrs;
std::vector<net::ReliableConnection *> rcs;
std::atomic<uint64_t> cpu_usage{0};

void send_recv(net::ReliableConnection *cur_rc) {
    ibv_sge recv_sge;
    ibv_recv_wr recv_wr, *bad_recv_wr = nullptr;

    memset(&recv_sge, 0, sizeof(recv_sge));
    memset(&recv_wr, 0, sizeof(recv_wr));

    recv_sge.addr = (uintptr_t)cur_rc->get_recv_buf();
    recv_sge.length = cur_rc->get_buffer_size();
    recv_sge.lkey = cur_rc->get_recv_mr()->lkey;

    recv_wr.wr_id = net::tl_net_res->next_wr_id++;
    net::tl_net_res->wrid_to_rc[recv_wr.wr_id] = cur_rc;
    recv_wr.sg_list = &recv_sge;
    recv_wr.num_sge = 1;

    if (ibv_post_recv(cur_rc->get_qp(), &recv_wr, &bad_recv_wr)) {
        std::cerr << "Failed to post receive request" << std::endl;
        std::exit(1);
    }
}


MNReply register_mem(size_t len) {
    // mmap len HUGE Page
    auto hugepage_addr = mmap(nullptr, len, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
    if (hugepage_addr == MAP_FAILED) {
        common::error("Failed to mmap huge page");
        return MNReply{MNTaskType::RegisterMemory, 0};
    }
    // Register the memory region
    ibv_mr *mr = ibv_reg_mr(net::g_net_res->get_pd(), hugepage_addr, len,
                            IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_REMOTE_READ);
    if (mr == nullptr) {
        // One of the reg_mr fail reason is numactl membind node wrong.
        common::error("Failed to register memory region, errno: %d", errno);
        return MNReply{MNTaskType::RegisterMemory, 0};
    }
    mrs.push_back(mr);
    MNReply reply;
    reply.task_type = MNTaskType::RegisterMemory;
    reply.remote_slab.addr = (uint64_t)hugepage_addr;
    reply.remote_slab.lkey = mr->lkey;
    reply.remote_slab.rkey = mr->rkey;
    return reply;
}

MNReply send_gc_overhead() {
    // mmap len HUGE Page
    // Register the memory region
    MNReply reply;
    reply.task_type = MNTaskType::GCOverhead;
    reply.gc_overhead.cpu_usage = cpu_usage.load();
    return reply;
}

void mn_runtime_destroy() {
    for (auto mr : mrs) {
        ibv_dereg_mr(mr);
    }

    for (auto rc : rcs) {
        delete rc;
    }
    delete net::tl_net_res;
    net::GlobalNetResource::g_destroy();
}

MNReply task_execute(MNTask task, net::ReliableConnection *cur_rc) {
    MNReply reply{MNTaskType::Empty, 0};
    switch (task.task_type) {
        case MNTaskType::RegisterMemory:
            reply = register_mem(task.register_memory_size);
            break;
        case MNTaskType::QPConnect: {
            common::info("QPConnect");
            net::ReliableConnection *new_rc = new net::ReliableConnection(net::g_net_res->send_wr_depth,
                net::g_net_res->recv_wr_depth, net::g_net_res->sge_num,
                net::g_net_res->sge_num, net::g_net_res->get_pd(),
                net::tl_net_res->send_cq, net::tl_net_res->recv_cq, task.info, cur_rc);
            send_recv(new_rc);
            rcs.push_back(new_rc);
            reply.task_type = MNTaskType::Empty; // No reply, replied in new_connect
            break;
        }
        case MNTaskType::Calc: {
            auto calc_task = task.calc_task;
            auto start = std::chrono::system_clock::now();
            execute_mn_calc_task(calc_task);
            auto end = std::chrono::system_clock::now();
            auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
            cpu_usage.fetch_add(duration);
            break;
        }
        case MNTaskType::Merge: {
            auto merge_rpc = task.merge_rpc;
            auto start = std::chrono::system_clock::now();
            mn_merge(merge_rpc);
            auto end = std::chrono::system_clock::now();
            auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
            cpu_usage.fetch_add(duration);
            break;
        }
        case MNTaskType::GCOverhead: {
            reply = send_gc_overhead();
            common::info("Get GC Overhead");
            break;
        }
        case MNTaskType::Exit:
            common::info("Exit");
            mn_runtime_destroy();
            exit(0);
            break;
        default:
            common::error("Unknown task type");
            break;
    }
    return reply;
}

void mns_connect(int local_node_id, const std::vector<std::string> &node_ips) {
    common::info("Connecting MNs, local node id: %d", local_node_id);
    int node_num = node_ips.size();
    for (int i = 0; i < node_num; i++) {
        std::string server_ip;
        if (i == local_node_id) {
            // Current node will be the client
            // Connect all server with node_id larger than local_node_id
            usleep(200000); // Sleep for a while to ensure all nodes are ready
            for (int j = local_node_id + 1; j < node_num; j++) {
                server_ip = node_ips[j];
                net::ReliableConnection *new_rc = new net::ReliableConnection(net::g_net_res->send_wr_depth,
                    net::g_net_res->recv_wr_depth, net::g_net_res->sge_num,
                    net::g_net_res->sge_num, net::g_net_res->get_pd(),
                    net::tl_net_res->send_cq, net::tl_net_res->recv_cq, server_ip, 1);
                net::mn_net_res.add_connection(j, new_rc);
            }
            break;
        } else {
            // Other nodes will be the server
            // Wait for the client to connect
            net::ReliableConnection *new_rc = new net::ReliableConnection(net::g_net_res->send_wr_depth,
                net::g_net_res->recv_wr_depth, net::g_net_res->sge_num,
                net::g_net_res->sge_num, net::g_net_res->get_pd(),
                net::tl_net_res->send_cq, net::tl_net_res->recv_cq, "", 1);
            net::mn_net_res.add_connection(i, new_rc);
        }
    }
    common::info("All MNs connected");
}

int main(int argc, char *argv[]) {
	common::info("Start MN runtime");
    std::string rdma_config_file = "";
    if (argc > 1) {
        rdma_config_file = argv[1];
    }
    common::info("RDMA config file: %s", rdma_config_file.c_str());
    if (net::GlobalNetResource::g_init(rdma_config_file, 1) != 0) {
        common::error("Failed to initialize RDMA (g_init)");
        return -1;
    }
    net::tl_net_res = new net::ThreadLocalNetResource();
    mn_calc_init();

    // Connect MNs with each other
    mns_connect(net::mn_net_res.get_local_mn_id(), net::mn_net_res.get_nodes_ip());

    // First sockect connection
    net::ReliableConnection first_rc(net::g_net_res->send_wr_depth,
        net::g_net_res->recv_wr_depth, net::g_net_res->sge_num,
        net::g_net_res->sge_num, net::g_net_res->get_pd(),
        net::tl_net_res->send_cq, net::tl_net_res->recv_cq, "");
    common::debug("First ReliableConnection created");

    // Add a recv request
    send_recv(&first_rc);
    auto node_id = net::mn_net_res.get_local_mn_id();
    auto node_num = net::mn_net_res.get_nodes_ip().size();
    for (int i = 0; i < node_num; i ++) {
        if (i == node_id) {
            continue; // Skip self
        }
        send_recv(net::mn_net_res.get_connection(i));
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

        net::ReliableConnection *cur_rc = net::tl_net_res->wrid_to_rc[wc.wr_id];
        net::tl_net_res->wrid_to_rc.erase(wc.wr_id);
        if (cur_rc == nullptr) {
            std::cerr << "Failed to find ReliableConnection" << std::endl;
            std::exit(1);
        }
        // Add a recv request
        send_recv(cur_rc);

        // Convert the received data to struct MNTask
        MNTask task = *(MNTask *)cur_rc->get_recv_buf();
        auto reply = task_execute(task, cur_rc);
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
        net::tl_net_res->wrid_to_rc[send_wr.wr_id] = cur_rc;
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
        net::tl_net_res->wrid_to_rc.erase(wc.wr_id);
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
