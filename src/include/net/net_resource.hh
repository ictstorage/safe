#ifndef __NET_RESOURCE_HH__
#define __NET_RESOURCE_HH__

#include "common/debug_info.hh"
#include "common/macros.hh"
#include "net/rc.hh"
#include <cstdint>
#include <string>
#include <infiniband/verbs.h>
#include <vector>


namespace net {

class GlobalNetResource {
friend class ThreadLocalNetResource;
public:
  GlobalNetResource(std::string device_name, int ib_port, int gid_idx,
                    std::vector<std::string> remote_ips)
      : device_name(device_name), ib_port(ib_port), gid_idx(gid_idx),
        remote_ips(remote_ips) {}
    ~GlobalNetResource(){}
    DISALLOW_COPY_AND_MOVE(GlobalNetResource);

    static int g_init(std::string rdma_config_file = "");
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
    volatile ReliableConnection *first_connection = nullptr;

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
    ThreadLocalNetResource() {
        mr_list.clear();
        send_cq = ibv_create_cq(g_net_res->get_ctx(),
        g_net_res->cqe_num, nullptr, nullptr, 0);
        if (send_cq == nullptr) {
            common::error("Failed to create send completion queue");
            std::exit(1);
        }

        recv_cq = ibv_create_cq(g_net_res->get_ctx(),
        g_net_res->cqe_num, nullptr, nullptr, 0);
        if (recv_cq == nullptr) {
            common::error("Failed to create receive completion queue");
            std::exit(1);
        }
    }
    ~ThreadLocalNetResource();
    DISALLOW_COPY_AND_MOVE(ThreadLocalNetResource);

    volatile uint64_t next_wr_id = 0;

    std::vector<ibv_mr *> mr_list;

    // CQ shared by all QPs in the same thread
    ibv_cq *send_cq;
    ibv_cq *recv_cq;
};

extern thread_local ThreadLocalNetResource *tl_net_res;

} // namespace net

#endif // __NET_RESOURCE_HH__