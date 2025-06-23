#include "net/net_resource.hh"
#include "common/debug_info.hh"
#include <fstream>
#include <iostream>
#include <string>


namespace net {

GlobalNetResource *g_net_res = nullptr;
thread_local ThreadLocalNetResource *tl_net_res = nullptr;
MNNetResource mn_net_res;

int GlobalNetResource::g_init(std::string rdma_config_file, int mn) {
    // If rdma config file name is "", use default file name
    if (rdma_config_file == "") {
        rdma_config_file = "rdma_config.json";
    }

    // Parse rdma config file
    std::ifstream file(rdma_config_file);
    if (!file) {
        common::error("Failed to open RDMA config file: %s", rdma_config_file.c_str());
        std::exit(1);
    }
    std::string content((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());

    // A simple helper lambda to extract a string value for a given key.
    auto extractValue = [](const std::string &key, const std::string &src) -> std::string {
        std::string searchKey = "\"" + key + "\":";
        size_t pos = src.find(searchKey);
        if (pos == std::string::npos)
            return "";
        pos = src.find("\"", pos + searchKey.size());
        if (pos == std::string::npos)
            return "";
        size_t end = src.find("\"", pos + 1);
        if (end == std::string::npos)
            return "";
        return src.substr(pos + 1, end - pos - 1);
    };

    // Extract fields from a JSON array containing a single object.
    std::string rdma_device = extractValue("rdma_device", content);
    std::string net_device = extractValue("net_device", content);
    std::string port = extractValue("port", content);
    std::string gid_index = extractValue("gid_index", content);
    std::string version = extractValue("version", content);
    std::string mn_ip_index = "-1";
    if (mn) {
        mn_ip_index = extractValue("mn_ip_index", content);
    }

    // Extract remote_ips array manually.
    std::vector<std::string> remote_ips_from_json;
    std::string remoteIpsKey = "\"remote_ips\":";
    size_t ripPos = content.find(remoteIpsKey);
    if (ripPos != std::string::npos) {
        size_t start = content.find("[", ripPos);
        size_t end = content.find("]", start);
        if (start != std::string::npos && end != std::string::npos) {
            std::string ipsStr = content.substr(start + 1, end - start - 1);
            size_t pos = 0;
            while (pos < ipsStr.size()) {
                size_t quote1 = ipsStr.find("\"", pos);
                if (quote1 == std::string::npos) break;
                size_t quote2 = ipsStr.find("\"", quote1 + 1);
                if (quote2 == std::string::npos) break;
                remote_ips_from_json.push_back(ipsStr.substr(quote1 + 1, quote2 - quote1 - 1));
                pos = quote2 + 1;
            }
        }
    }
    if (mn) {
        if (mn_ip_index == "-1") {
            common::error("MN IP index is not set in the RDMA config file");
            std::exit(1);
        }
        mn_net_res.init(mn_ip_index, remote_ips_from_json);
    }

    g_net_res = new GlobalNetResource(rdma_device, std::stoi(port), std::stoi(gid_index), remote_ips_from_json);

    // Create RDMA context
    ibv_device **dev_list;
    dev_list = ibv_get_device_list(nullptr);
    for (int i = 0; dev_list[i] != nullptr; i++) {
        if (std::string(ibv_get_device_name(dev_list[i])) == g_net_res->device_name) {
            g_net_res->ctx = ibv_open_device(dev_list[i]);
            break;
        }
    }
    ibv_free_device_list(dev_list);
    if (g_net_res->ctx == nullptr) {
        common::error("Failed to find RDMA device, %s", g_net_res->device_name.c_str());
        std::exit(1);
    }

    // Create protection domain
    g_net_res->pd = ibv_alloc_pd(g_net_res->ctx);
    if (g_net_res->pd == nullptr) {
        common::error("Failed to allocate protection domain");
        std::exit(1);
    }

    // Get port attributes
    g_net_res->port_attr = new ibv_port_attr();
    if (ibv_query_port(g_net_res->ctx, g_net_res->ib_port, g_net_res->port_attr) != 0) {
        common::error("Failed to query port attributes");
        std::exit(1);
    }

    // Get GID
    g_net_res->gid = new ibv_gid();
    if (ibv_query_gid(g_net_res->ctx, g_net_res->ib_port, g_net_res->gid_idx, g_net_res->gid) != 0) {
        common::error("Failed to query GID");
        std::exit(1);
    }

    // Get device attributes
    g_net_res->dev_attr = new ibv_device_attr();
    if (ibv_query_device(g_net_res->ctx, g_net_res->dev_attr) != 0) {
        common::error("Failed to query device attributes");
        std::exit(1);
    }
    // Print device attributes
    // std::cout << g_net_res->toString() << std::endl;

    return 0;
}

std::string GlobalNetResource::toString() {
    std::string res = "device_name: " + device_name + "\n";
    res += "ib_port: " + std::to_string(ib_port) + "\n";
    res += "gid_idx: " + std::to_string(gid_idx) + "\n";
    for (auto &ip : remote_ips) {
        res += "remote_ip: " + ip + "\n";
    }

    // Add device attributes
    res += "max_qp_wr: " + std::to_string(dev_attr->max_qp_wr) + "\n";
    res += "max_sge: " + std::to_string(dev_attr->max_sge) + "\n";
    res += "max_cqe: " + std::to_string(dev_attr->max_cqe) + "\n";
    res += "max_mr: " + std::to_string(dev_attr->max_mr) + "\n";
    res += "max_pd: " + std::to_string(dev_attr->max_pd) + "\n";
    res += "max_qp: " + std::to_string(dev_attr->max_qp) + "\n";
    res += "max_srq: " + std::to_string(dev_attr->max_srq) + "\n";
    res += "max_cq: " + std::to_string(dev_attr->max_cq) + "\n";
    res += "max_mr_size: " + std::to_string(dev_attr->max_mr_size) + "\n";
    return res;
}
void GlobalNetResource::g_destroy() {
    if (g_net_res != nullptr) {
        if (g_net_res->gid != nullptr) {
            delete g_net_res->gid;
        }
        if (g_net_res->port_attr != nullptr) {
            delete g_net_res->port_attr;
        }
        if (g_net_res->pd != nullptr) {
            ibv_dealloc_pd(g_net_res->pd);
        }
        if (g_net_res->ctx != nullptr) {
            ibv_close_device(g_net_res->ctx);
        }
        if (g_net_res->dev_attr != nullptr) {
            delete g_net_res->dev_attr;
        }
        delete g_net_res;
    }
}

ThreadLocalNetResource::ThreadLocalNetResource() {
    // Create completion queues
    send_cq = ibv_create_cq(g_net_res->ctx, 1000, nullptr, nullptr, 0);
    if (send_cq == nullptr) {
        common::error("Failed to create send completion queue");
        std::exit(1);
    }
    recv_cq = ibv_create_cq(g_net_res->ctx, 1000, nullptr, nullptr, 0);
    if (recv_cq == nullptr) {
        common::error("Failed to create receive completion queue");
        std::exit(1);
    }
}

ThreadLocalNetResource::~ThreadLocalNetResource() {
    // release cqs
    ibv_destroy_cq(send_cq);
    ibv_destroy_cq(recv_cq);

    // destory all the QPs
    for (auto &rc : rcs) {
        delete rc;
    }
}

} // namespace net