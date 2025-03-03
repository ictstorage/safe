#include "net/net_resource.hh"
#include "common/debug_info.hh"
#include <fstream>
#include <iostream>
#include <string>


namespace net {

GlobalNetResource *g_net_res = nullptr;
thread_local ThreadLocalNetResource *tl_net_res = nullptr;

int GlobalNetResource::g_init(std::string rdma_config_file) {
    // If rdma config file name is "", use default file name
    if (rdma_config_file == "") {
        rdma_config_file = "rdma_config.json";
    }

    // Parse rdma config file
    std::ifstream file(rdma_config_file);
    if (!file) {
        common::error("Failed to open RDMA config file");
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

    g_net_res = new GlobalNetResource(rdma_device, std::stoi(port), std::stoi(gid_index), remote_ips_from_json);
    // Print the extracted fields from g_net_res
    common::info("rdma_device: %s", g_net_res->device_name.c_str());
    common::info("port: %d", g_net_res->ib_port);
    common::info("gid_index: %d", g_net_res->gid_idx);
    for (auto &ip : g_net_res->remote_ips) {
        common::info("remote_ip: %s", ip.c_str());
    }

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
        common::error("Failed to find RDMA device");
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
    return 0;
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
        delete g_net_res;
    }
}


} // namespace net