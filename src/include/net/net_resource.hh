#ifndef __NET_RESOURCE_HH__
#define __NET_RESOURCE_HH__

#include "common/macros.hh"
#include <string>
#include <infiniband/verbs.h>
#include <vector>


namespace net {

class GlobalNetResource {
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

private:
    std::string device_name;
    int ib_port;
    int gid_idx;

    ibv_context *ctx = nullptr;
    ibv_pd *pd = nullptr;
    ibv_gid *gid = nullptr;
    ibv_port_attr *port_attr = nullptr;

};

extern GlobalNetResource *g_net_res;

class ThreadLocalNetResource {
public:
    ThreadLocalNetResource();
    ~ThreadLocalNetResource();
    DISALLOW_COPY_AND_MOVE(ThreadLocalNetResource);

private:
    std::vector<ibv_mr *> mr_list;

    ibv_cq *send_cq;
    ibv_cq *recv_cq;
};

extern thread_local ThreadLocalNetResource *tl_net_res;

} // namespace net

#endif // __NET_RESOURCE_HH__