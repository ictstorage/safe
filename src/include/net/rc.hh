#ifndef __RC_HH__
#define __RC_HH__

#include "common/macros.hh"
#include <cstdint>
#include <infiniband/verbs.h>
#include <string>
#include <sys/types.h>

namespace net {

struct QPConnectInfo {
  uint32_t qp_num;
  uint16_t lid;
  ibv_gid gid;
} __attribute__((packed));

struct RemoteSlabInfo {
    uint64_t r_addr;
    uint32_t lkey;
    uint32_t rkey;
}__attribute__((packed));

class ReliableConnection {
public:
  // If server_ip is "", the connection is a server and wait for client to
  // connect.
  // Use existing ReliableConnection to create a new one if existing_rc is not
  // nullptr.
  ReliableConnection(uint32_t max_send_wr, uint32_t max_recv_wr,
                     uint32_t max_send_sge, uint32_t max_recv_sge, ibv_pd *pd,
                     ibv_cq *send_cq, ibv_cq *recv_cq, std::string server_ip,
                     int mn = 0, int remote_port = 7425);

  // Used for client to connect to server
  ReliableConnection(uint32_t max_send_wr, uint32_t max_recv_wr,
                     uint32_t max_send_sge, uint32_t max_recv_sge, ibv_pd *pd,
                     ibv_cq *send_cq, ibv_cq *recv_cq,
                     ReliableConnection *existing_rc, int remote_port = 7425);
  // Used for server to accept client
  ReliableConnection(uint32_t max_send_wr, uint32_t max_recv_wr,
                     uint32_t max_send_sge, uint32_t max_recv_sge, ibv_pd *pd,
                     ibv_cq *send_cq, ibv_cq *recv_cq, QPConnectInfo client_info,
                     ReliableConnection *existing_rc, int remote_port = 7425);
  ~ReliableConnection() {
    ibv_dereg_mr(send_mr);
    ibv_dereg_mr(recv_mr);
    ibv_destroy_qp(qp);
    free(send_buf);
    free(recv_buf);
  }
  DISALLOW_COPY_AND_MOVE(ReliableConnection);

  ibv_qp *get_qp() { return qp; }
  void *get_send_buf() { return send_buf; }
  ibv_mr *get_send_mr() { return send_mr; }
  void *get_recv_buf() { return recv_buf; }
  ibv_mr *get_recv_mr() { return recv_mr; }
  int get_buffer_size() { return buffer_size; }
  int get_remote_node_id() { return remote_node_id; }
  void set_remote_node_id(int node_id) { remote_node_id = node_id; }

  RemoteSlabInfo req_mem(size_t len);

private:
  ibv_qp *qp;
  uint32_t max_send_wr;
  uint32_t max_recv_wr;
  uint32_t max_send_sge;
  uint32_t max_recv_sge;

  // CQ shared by all QPs in the same thread
  // Get from ThreadLocalNetResource
  ibv_cq *send_cq;
  ibv_cq *recv_cq;

  // Buffer for RPC
  int buffer_size = 4096;
  void *send_buf;
  ibv_mr *send_mr;
  void *recv_buf;
  ibv_mr *recv_mr;

  // Remote Server Information
  int remote_node_id;
  int remote_port;
};

} // namespace net

#endif // __RC_HH__