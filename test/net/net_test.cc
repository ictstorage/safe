#include <cstring>
#include <infiniband/verbs.h>
#include <iostream>
#include <thread>
#include <unistd.h>
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "net/net_resource.hh"
#include "net/rc.hh"

int server() {
    net::tl_net_res = new net::ThreadLocalNetResource();
    ibv_device_attr attr = net::g_net_res->get_device_attr();
    auto max_send_wr = 4096;
    auto max_recv_wr = 4096;
    auto max_send_sge = 16;
    auto max_recv_sge = 16;
    auto cq = ibv_create_cq(net::g_net_res->get_ctx(), 1000, nullptr, nullptr, 0);
    if (cq == nullptr) {
        std::cerr << "Failed to create send completion queue" << std::endl;
        std::exit(1);
    }

    net::ReliableConnection rc(max_send_wr, max_recv_wr, max_send_sge, max_recv_sge, net::g_net_res->get_pd(), cq, cq, "");
    void *send_buf = rc.get_send_buf();
    ibv_mr *send_mr = rc.get_send_mr();
    void *recv_buf = rc.get_recv_buf();
    ibv_mr *recv_mr = rc.get_recv_mr();
    ibv_qp *qp = rc.get_qp();

    // Add a recv request
    ibv_sge recv_sge;
    ibv_recv_wr recv_wr, *bad_recv_wr = nullptr;

    memset(&recv_sge, 0, sizeof(recv_sge));
    memset(&recv_wr, 0, sizeof(recv_wr));

    recv_sge.addr = (uintptr_t)recv_buf;
    recv_sge.length = rc.get_buffer_size();
    recv_sge.lkey = recv_mr->lkey;

    recv_wr.wr_id = net::tl_net_res->next_wr_id++;
    recv_wr.sg_list = &recv_sge;
    recv_wr.num_sge = 1;

    if (ibv_post_recv(qp, &recv_wr, &bad_recv_wr)) {
        std::cerr << "Failed to post receive request" << std::endl;
        std::exit(1);
    }

    while (true) {
        // Poll for completion
        // wait for the receive completion
        ibv_wc wc;
        while (true) {
            while(ibv_poll_cq(cq, 1, &wc) == 0);
            if (wc.status != IBV_WC_SUCCESS) {
                std::cerr << "Failed to receive message, wc status: " << ibv_wc_status_str(wc.status) << std::endl;
                std::exit(1);
            }
            if (wc.opcode == IBV_WC_RECV) {
                std::cout << "Receive message: " << (char *)recv_buf << std::endl;
                break;
            } else if (wc.opcode == IBV_WC_SEND) {
                std::cout << "Send message: " << (char *)send_buf << std::endl;
            } else {
                std::cerr << "Unexpected opcode" << std::endl;
                std::exit(1);
            }
        }

        ibv_sge recv_sge;
        ibv_recv_wr recv_wr, *bad_recv_wr = nullptr;

        memset(&recv_sge, 0, sizeof(recv_sge));
        memset(&recv_wr, 0, sizeof(recv_wr));

        recv_sge.addr = (uintptr_t)recv_buf;
        recv_sge.length = rc.get_buffer_size();
        recv_sge.lkey = recv_mr->lkey;

        recv_wr.wr_id = net::tl_net_res->next_wr_id++;
        recv_wr.sg_list = &recv_sge;
        recv_wr.num_sge = 1;

        if (ibv_post_recv(qp, &recv_wr, &bad_recv_wr)) {
            std::cerr << "Failed to post receive request" << std::endl;
            std::exit(1);
        }
        // Send a message
        std::string s((char *)recv_buf);
        memcpy(send_buf, s.c_str(), strlen(s.c_str()) + 1);
        ibv_sge send_sge;
        ibv_send_wr send_wr, *bad_send_wr = nullptr;

        memset(&send_sge, 0, sizeof(send_sge));
        memset(&send_wr, 0, sizeof(send_wr));

        send_sge.addr = (uintptr_t)send_buf;
        send_sge.length = rc.get_buffer_size();
        send_sge.lkey = send_mr->lkey;

        send_wr.wr_id = net::tl_net_res->next_wr_id++;
        send_wr.sg_list = &send_sge;
        send_wr.num_sge = 1;
        send_wr.opcode = IBV_WR_SEND;

        if (ibv_post_send(qp, &send_wr, &bad_send_wr)) {
            std::cerr << "Failed to post send request" << std::endl;
            std::exit(1);
        }

    }


    return 0;
}
// TEST #1: Create a new ReliableConnection
void test_1(){
    net::tl_net_res = new net::ThreadLocalNetResource();
    ibv_device_attr attr = net::g_net_res->get_device_attr();
    auto max_send_wr = 4096;
    auto max_recv_wr = 4096;
    auto max_send_sge = 16;
    auto max_recv_sge = 16;
    auto send_cq = ibv_create_cq(net::g_net_res->get_ctx(), net::g_net_res->cqe_num, nullptr, nullptr, 0);
    if (send_cq == nullptr) {
        std::cerr << "Failed to create send completion queue" << std::endl;
        std::exit(1);
    }
    auto recv_cq = ibv_create_cq(net::g_net_res->get_ctx(), net::g_net_res->cqe_num, nullptr, nullptr, 0);
    if (recv_cq == nullptr) {
        std::cerr << "Failed to create receive completion queue" << std::endl;
        std::exit(1);
    }

    std::string server_ip = net::g_net_res->remote_ips[0];

    common::info("Server IP: %s", server_ip.c_str());
    net::ReliableConnection rc(max_send_wr, max_recv_wr, max_send_sge, max_recv_sge, net::g_net_res->get_pd(), send_cq, recv_cq, server_ip);

    // Use rc to do rdma send-recv
    void *send_buf = rc.get_send_buf();
    ibv_mr *send_mr = rc.get_send_mr();
    void *recv_buf = rc.get_recv_buf();
    ibv_mr *recv_mr = rc.get_recv_mr();
    ibv_qp *qp = rc.get_qp();

    // Do 1000 iterations of send-recv
    for (int i = 0; i < 1000; i ++) {
        ibv_sge recv_sge;
        ibv_recv_wr recv_wr, *bad_recv_wr = nullptr;

        memset(&recv_sge, 0, sizeof(recv_sge));
        memset(&recv_wr, 0, sizeof(recv_wr));

        recv_sge.addr = (uintptr_t)recv_buf;
        recv_sge.length = rc.get_buffer_size();
        recv_sge.lkey = recv_mr->lkey;

        recv_wr.wr_id = net::tl_net_res->next_wr_id++;
        recv_wr.sg_list = &recv_sge;
        recv_wr.num_sge = 1;

        if (ibv_post_recv(qp, &recv_wr, &bad_recv_wr)) {
            std::cerr << "Failed to post receive request" << std::endl;
            std::exit(1);
        }

        // Send a message
        std::string s = "Hello, RDMA!" + std::to_string(i);
        memcpy(send_buf, s.c_str(), strlen(s.c_str()) + 1);
        ibv_sge send_sge;
        ibv_send_wr send_wr, *bad_send_wr = nullptr;

        memset(&send_sge, 0, sizeof(send_sge));
        memset(&send_wr, 0, sizeof(send_wr));

        send_sge.addr = (uintptr_t)send_buf;
        send_sge.length = rc.get_buffer_size();
        send_sge.lkey = send_mr->lkey;

        send_wr.wr_id = net::tl_net_res->next_wr_id++;
        send_wr.sg_list = &send_sge;
        send_wr.num_sge = 1;
        send_wr.opcode = IBV_WR_SEND;
        send_wr.send_flags = IBV_SEND_SIGNALED;

        if (ibv_post_send(qp, &send_wr, &bad_send_wr)) {
            std::cerr << "Failed to post send request" << std::endl;
            std::exit(1);
        }

        // Poll for completion
        ibv_wc wc;
        memset(&wc, 0, sizeof(wc));
        while (true) {
            while(ibv_poll_cq(send_cq, 1, &wc) == 0);
            if (wc.status != IBV_WC_SUCCESS) {
                std::cerr << "Failed to send message" << std::endl;
                std::exit(1);
            }
            if (wc.opcode == IBV_WC_SEND) {
                std::cout << "Send message: " << (char *)send_buf << std::endl;
                break;
            } else {
                std::cerr << "Unexpected opcode" << std::endl;
                std::exit(1);
            }
        }
        // wait for the receive completion
        while (true) {
            while(ibv_poll_cq(recv_cq, 1, &wc) == 0);
            if (wc.status != IBV_WC_SUCCESS) {
                std::cerr << "Failed to receive message" << std::endl;
                std::exit(1);
            }
            if (wc.opcode == IBV_WC_RECV) {
                std::cout << "Receive message: " << (char *)recv_buf << std::endl;
                break;
            } else {
                std::cerr << "Unexpected opcode" << std::endl;
                std::exit(1);
            }
        }
    }
}

// TEST #2: Use existing ReliableConnection to create a new one
void test_2(){
    DEBUG_ASSERT(net::tl_net_res == nullptr, "tl_net_res is not nullptr");
    net::tl_net_res = new net::ThreadLocalNetResource();
    net::ReliableConnection *ex_rc = const_cast<net::ReliableConnection *>(net::g_net_res->first_connection[0]);
    net::ReliableConnection rc(4096, 4096, 16, 16, net::g_net_res->get_pd(),
    net::tl_net_res->send_cq, net::tl_net_res->recv_cq, ex_rc);
}

// // TEST #3: Multi-thread ReliableConnection creation
// {


//     }

int main(int argc, char **argv) {
    // Initialize RDMA
    if (net::GlobalNetResource::g_init() != 0) {
        std::cerr << "Failed to initialize RDMA (g_init)" << std::endl;
        return -1;
    }
    std::cout << "RDMA initialized successfully." << std::endl;
    int test_no = argv[1] ? std::stoi(argv[1]) : 0;
    int if_server = argv[2] ? std::stoi(argv[2]) : 0;

    if (if_server == 1) {
        if (test_no == 1) {
            server();
        } else { // Test #2 need to use mn_runtime as server.
            std::cerr << "Invalid test number" << std::endl;
        }
    } else {
        if (test_no == 1) {
            test_1();
        } else if (test_no == 2) {
            net::tl_net_res = new net::ThreadLocalNetResource();
            std::string server_ip = net::g_net_res->remote_ips[0];
            net::ReliableConnection rc(4096, 4096, 16, 16, net::g_net_res->get_pd(), net::tl_net_res->send_cq, net::tl_net_res->recv_cq, server_ip);
            DEBUG_ASSERT(net::g_net_res->first_connection[0], "first_connection is nullptr");
            std::thread t(test_2);

            t.join();
        } else if (test_no == 3) {
            // test_3();
        } else {
            std::cerr << "Invalid test number" << std::endl;
        }
    }

    // Cleanup RDMA resources
    net::GlobalNetResource::g_destroy();
    std::cout << "RDMA destroyed successfully." << std::endl;

    return 0;
}
