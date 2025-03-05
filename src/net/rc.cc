#include "net/rc.hh"
#include "common/debug_info.hh"
#include "common/debug_assert.hh"
#include "net/net_resource.hh"
#include <asm-generic/errno.h>
#include <cstring>
#include <infiniband/verbs.h>
#include <netinet/in.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>

namespace net {

struct QPConnectInfo {
    uint32_t qp_num;
    uint16_t lid;
    ibv_gid gid;
}__attribute__((packed));

static void send_all(int sockfd, const void* buffer, size_t length) {
    const char* ptr = static_cast<const char*>(buffer);
    size_t bytes_sent = 0;
    while (bytes_sent < length) {
        ssize_t result = send(sockfd, ptr + bytes_sent, length - bytes_sent, 0);
        if (result <= 0) {
            if (errno == EINTR) continue;  // retry if interrupted by signal
            common::error("Failed to send data, %s", strerror(errno));
            exit(1);
        }
        bytes_sent += result;
    }
}

static void recv_all(int sockfd, void* buffer, size_t length) {
    char* ptr = static_cast<char*>(buffer);
    size_t bytes_received = 0;
    while (bytes_received < length) {
        ssize_t result = recv(sockfd, ptr + bytes_received, length - bytes_received, 0);
        if (result <= 0) {
            if (errno == EINTR) continue;  // retry if interrupted by signal
            common::error("Failed to receive data, %s", strerror(errno));
            exit(1);
        }
        bytes_received += result;
    }
}

ReliableConnection::ReliableConnection(uint32_t max_send_wr,
                                       uint32_t max_recv_wr,
                                       uint32_t max_send_sge,
                                       uint32_t max_recv_sge, ibv_pd *pd,
                                       ibv_cq *send_cq, ibv_cq *recv_cq,
                                       int remote_node_id, ReliableConnection *existing_rc,
                                       int remote_port)
    : max_send_wr(max_send_wr), max_recv_wr(max_recv_wr),
      max_send_sge(max_send_sge), max_recv_sge(max_recv_sge), send_cq(send_cq),
      recv_cq(recv_cq), remote_node_id(remote_node_id),
      remote_port(remote_port) {
    // Create a QP
    ibv_qp_init_attr qp_init_attr;
    memset(&qp_init_attr, 0, sizeof(qp_init_attr));
    qp_init_attr.qp_type = IBV_QPT_RC;
    qp_init_attr.send_cq = send_cq;
    qp_init_attr.recv_cq = recv_cq;
    qp_init_attr.cap.max_send_wr = max_send_wr;
    qp_init_attr.cap.max_recv_wr = max_recv_wr;
    qp_init_attr.cap.max_send_sge = max_send_sge;
    qp_init_attr.cap.max_recv_sge = max_recv_sge;
    qp_init_attr.sq_sig_all = 1;
    qp = ibv_create_qp(pd, &qp_init_attr);
    if (qp == nullptr) {
        common::error("Failed to create QP");
        exit(1);
    }

    // Register memory region for send buffer and recv buffer
    int mr_flags = IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_REMOTE_READ;
    send_buf = malloc(max_send_wr * sizeof(ibv_send_wr));
    send_mr = ibv_reg_mr(pd, send_buf, max_send_wr * sizeof(ibv_send_wr), mr_flags);
    if (send_mr == nullptr) {
        common::error("Failed to register memory region for send buffer");
        exit(1);
    }

    recv_buf = malloc(max_recv_wr * sizeof(ibv_recv_wr));
    recv_mr = ibv_reg_mr(pd, recv_buf, max_recv_wr * sizeof(ibv_recv_wr), mr_flags);
    if (recv_mr == nullptr) {
        common::error("Failed to register memory region for recv buffer");
        exit(1);
    }

    //==========================================================================
    // Exchange QP information with remote node
    QPConnectInfo local_qp_info, remote_qp_info;
    memset(&local_qp_info, 0, sizeof(local_qp_info));
    local_qp_info.qp_num = qp->qp_num;
    local_qp_info.lid = g_net_res->get_port_attr().lid;
    local_qp_info.gid = g_net_res->get_gid();
    memset(&remote_qp_info, 0, sizeof(remote_qp_info));
    if (existing_rc) {
        // Via existing ReliableConnection
        // Use RDMA two-sided connection to exchange QP information
        DEBUG_PANIC("Not implemented");
        // ibv_send_wr send_wr;
        // memset(&send_wr, 0, sizeof(send_wr));
    } else {
        // Via socket
        int conn_fd = -1;
        std::string remote_ip = "";
        if (remote_node_id == -1) {
            // Server
            // Wait for client to connect
            struct sockaddr_in server_addr;
            bzero(&server_addr, sizeof(server_addr));
            server_addr.sin_family = AF_INET;
            server_addr.sin_port = htons(remote_port);
            server_addr.sin_addr.s_addr = htonl(INADDR_ANY);

            int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
            if (listen_fd < 0) {
                common::error("Failed to create socket");
                exit(1);
            }

            int reuse = 1;
            setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
            if (bind(listen_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
                common::error("Failed to bind socket");
                exit(1);
            }

            int err = listen(listen_fd, 1);
            if (err < 0) {
                common::error("Failed to listen");
                exit(1);
            }

            struct sockaddr_in client_addr;
            socklen_t client_addr_len = sizeof(client_addr);
            common::debug("Waiting for client to connect...");
            conn_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &client_addr_len);
            if (conn_fd < 0) {
                common::error("Failed to accept connection");
                exit(1);
            }
            close(listen_fd);
        } else {
            // Client
            // Connect to server
            struct sockaddr_in server_addr;
            bzero(&server_addr, sizeof(server_addr));
            server_addr.sin_family = AF_INET;
            server_addr.sin_port = htons(remote_port);
            server_addr.sin_addr.s_addr = inet_addr(remote_ip.c_str());

            conn_fd = socket(AF_INET, SOCK_STREAM, 0);
            if (conn_fd < 0) {
                common::error("Failed to create socket");
                exit(1);
            }

            if (connect(conn_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
                common::error("Failed to connect to server");
                exit(1);
            }
        }

        int write_bytes = 0, read_bytes = 0;

        if (remote_node_id == -1) {
            // Server
            // Send local QP information to client
            send_all(conn_fd, &local_qp_info, sizeof(local_qp_info));
            // Receive remote QP information from client
            recv_all(conn_fd, &remote_qp_info, sizeof(remote_qp_info));
        } else {
            // Client
            // Receive remote QP information from server
            recv_all(conn_fd, &remote_qp_info, sizeof(remote_qp_info));
            // Send local QP information to server
            send_all(conn_fd, &local_qp_info, sizeof(local_qp_info));
        }
        close(conn_fd);
    }
    // End: Exchange QP information with remote node
    //==========================================================================

    // Connect QPs
    ibv_qp_attr qp_attr;
    memset(&qp_attr, 0, sizeof(qp_attr));
    qp_attr.qp_state = IBV_QPS_INIT;
    qp_attr.pkey_index = 0;
    qp_attr.port_num = g_net_res->get_ib_port();
    qp_attr.qp_access_flags = IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_WRITE | IBV_ACCESS_REMOTE_READ;
    if (ibv_modify_qp(qp, &qp_attr, IBV_QP_STATE | IBV_QP_PKEY_INDEX | IBV_QP_PORT | IBV_QP_ACCESS_FLAGS) != 0) {
        common::error("Failed to modify QP to INIT");
        exit(1);
    }

    memset(&qp_attr, 0, sizeof(qp_attr));
    qp_attr.qp_state = IBV_QPS_RTR;
    qp_attr.path_mtu = IBV_MTU_1024;
    qp_attr.dest_qp_num = remote_qp_info.qp_num;
    qp_attr.rq_psn = 0;
    qp_attr.max_dest_rd_atomic = 16;
    qp_attr.min_rnr_timer = 12;
    qp_attr.ah_attr.is_global = 0;
    qp_attr.ah_attr.dlid = remote_qp_info.lid;
    qp_attr.ah_attr.sl = 0;
    qp_attr.ah_attr.src_path_bits = 0;
    qp_attr.ah_attr.port_num = g_net_res->get_ib_port();
    if (g_net_res->get_gid_idx() >= 0) {
        qp_attr.ah_attr.is_global = 1;
        qp_attr.ah_attr.grh.dgid = remote_qp_info.gid;
        qp_attr.ah_attr.grh.sgid_index = g_net_res->get_gid_idx();
        qp_attr.ah_attr.grh.hop_limit = 0xFF;
        qp_attr.ah_attr.grh.traffic_class = 0;
        qp_attr.ah_attr.grh.flow_label = 0;
    }
    if (ibv_modify_qp(qp, &qp_attr, IBV_QP_STATE | IBV_QP_AV | IBV_QP_PATH_MTU | IBV_QP_DEST_QPN |
    IBV_QP_RQ_PSN | IBV_QP_MAX_DEST_RD_ATOMIC | IBV_QP_MIN_RNR_TIMER)) {
        common::error("Failed to modify QP to RTR");
        exit(1);
    }

    memset(&qp_attr, 0, sizeof(qp_attr));
    qp_attr.qp_state = IBV_QPS_RTS;
    qp_attr.timeout = 14;
    qp_attr.retry_cnt = 7;
    qp_attr.rnr_retry = 7;
    qp_attr.sq_psn = 0;
    qp_attr.max_rd_atomic = 16;
    qp_attr.max_dest_rd_atomic = 16;
	int flags = IBV_QP_STATE | IBV_QP_TIMEOUT | IBV_QP_RETRY_CNT |
	        IBV_QP_RNR_RETRY | IBV_QP_SQ_PSN | IBV_QP_MAX_QP_RD_ATOMIC;
    if (ibv_modify_qp(qp, &qp_attr, flags)) {
        common::error("Failed to modify QP to RTS");
        exit(1);
    }

    if (g_net_res->first_connection == nullptr) {
        g_net_res->first_connection = this;
        common::debug("Initial Reliable Connection established");
    }
}

} // namespace net