#ifndef __NET_RESOURCE_HH__
#define __NET_RESOURCE_HH__

#include "common/debug_info.hh"
#include "common/macros.hh"
#include "net/rc.hh"
#include <cstdint>
#include <string>
#include <infiniband/verbs.h>
#include <unordered_map>
#include <vector>


namespace net {

class MNNetResource {
public:
    void init(std::string node_id, std::vector<std::string> nodes_ip) {
        this->node_id = std::stoi(node_id);
        this->nodes_ip = nodes_ip;
        connections.resize(nodes_ip.size(), nullptr);
    }

    std::string get_node_ip(int node_id) {
        if (node_id < 0 || node_id >= nodes_ip.size()) {
            return "";
        }
        return nodes_ip[node_id];
    }

    int get_local_mn_id() {
        return node_id;
    }

    const std::vector<std::string>& get_nodes_ip() const {
        return nodes_ip;
    }

    void add_connection(int node_id, net::ReliableConnection *rc) {
        if (node_id < 0 || node_id >= connections.size()) {
            common::error("Invalid node_id: %d", node_id);
            return;
        }
        if (connections[node_id] != nullptr) {
            common::error("Connection to node %d already exists", node_id);
            return;
        }
        connections[node_id] = rc;
    }

    net::ReliableConnection *get_connection(int node_id) {
        if (node_id < 0 || node_id >= connections.size()) {
            return nullptr;
        }
        return connections[node_id];
    }

private:
    int node_id = -1;
    std::vector<std::string> nodes_ip;
    std::vector<net::ReliableConnection *> connections; // Connections to other MNs
};
extern MNNetResource mn_net_res;

class GlobalNetResource {
friend class ThreadLocalNetResource;
public:
  GlobalNetResource(std::string device_name, int ib_port, int gid_idx,
                    std::vector<std::string> remote_ips)
      : device_name(device_name), ib_port(ib_port), gid_idx(gid_idx),
        remote_ips(remote_ips) {
            memset(&first_connection, 0, sizeof(first_connection));
        }
    ~GlobalNetResource(){}
    DISALLOW_COPY_AND_MOVE(GlobalNetResource);

    static int g_init(std::string rdma_config_file = "", int mn = 0); // mn means if this is a MN node, if not, it is a CN node
    static void g_destroy();

    std::vector<std::string> remote_ips;

    ibv_context *get_ctx() { return ctx; }
    ibv_pd *get_pd() { return pd; }
    ibv_gid get_gid() { return *gid; }
    ibv_port_attr get_port_attr() { return *port_attr; }
    int get_ib_port() { return ib_port; }
    int get_gid_idx() { return gid_idx; }
    ibv_device_attr get_device_attr() { return *dev_attr; }

    std::string toString();
    // This connection will be used to exchange QP information with remote node
    volatile ReliableConnection *first_connection[32]; // Assume at most 32 nodes

    int send_wr_depth = 4096;
    int recv_wr_depth = 4096;
    int sge_num = 16;
    int cqe_num = 4096;

private:
    std::string device_name;
    int ib_port;
    int gid_idx;

    ibv_context *ctx = nullptr;
    ibv_pd *pd = nullptr;
    ibv_gid *gid = nullptr;
    ibv_port_attr *port_attr = nullptr;
    ibv_device_attr *dev_attr = nullptr;

};

extern GlobalNetResource *g_net_res;

class ThreadLocalNetResource {
public:
    ThreadLocalNetResource();
    ~ThreadLocalNetResource();
    DISALLOW_COPY_AND_MOVE(ThreadLocalNetResource);

    volatile uint64_t next_wr_id = 0;

    // CQ shared by all QPs in the same thread
    ibv_cq *send_cq;
    ibv_cq *recv_cq;

    // Get ReliableConnection of wr by wr_id
    std::unordered_map<uint64_t, ReliableConnection *> wrid_to_rc;
    std::vector<ReliableConnection *> rcs;
};

extern thread_local ThreadLocalNetResource *tl_net_res;

} // namespace net

#endif // __NET_RESOURCE_HH__