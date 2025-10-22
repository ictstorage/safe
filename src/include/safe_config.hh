#ifndef SAFE_CONFIG_HH
#define SAFE_CONFIG_HH

#include "api/pointer.hh"
#include "common/macros.hh"
#include "mm/page.hh"
#include <climits>
#include <cstdint>
#include <string>
#include <vector>

namespace safe {

struct Option {
    char short_name;
    std::string long_name;
    std::string desc;
    bool has_arg;
    int arg_no;
};

class TestConfig {
public:
    int thread_num  = 1;
    std::string trace_file_name = "";
    int obj_size = 0; // Used for equal object size tests
    uint64_t td_cap = 350 * MiB;
};

extern TestConfig test_config;

class SafeConfig {
public:
    // PageHeap
    //===================================================================
    // Maximum pages usage in local memory.
    uint64_t max_pages_usage_local;

    // Maximum pages usage in remote memory.
    uint64_t max_pages_usage_remote;

    // Small slabs are less or equal than max_small_slab_pages
    // Use 1MB(128 8KiB pages) default.
    uint32_t max_small_slab_pages = 128;

    // Least pages mmapped one time.
    uint32_t least_mmap_pages = 16 * MiB / mm::page_size_;

    uint64_t max_cache_size_per_size_class = 256 * KiB;
    //===================================================================

    // Filtering
    //===================================================================
    // Least interval between two filtering operations on the same slab.
    // 10ms default.
    uint64_t interval_us = 10 * 1000;
    int filtering_threads_num = 4;
    //===================================================================

    // Evicting
    //===================================================================
    int evict_threads_num = 4;
    // int min_evicting_size = 256;
    int min_evicting_size = 8;
    int border_size = INT_MAX;
    //===================================================================

    // Remote Memory Compaction
    //===================================================================
    bool remote_memory_compaction = false;
    bool remote_memory_defrag = false;
    int remote_compaction_threads_num = 2;
    //====================================================================

    // API
    //===================================================================
    // Object allocation timeout, ms
    uint32_t object_allocation_timeout = 10000;
    Granularity granularity = slab_granularity;
    bool degraded_mode = false;
    int failure_node_id = 1; // Used for degraded mode, default is 1
    //===================================================================

    // Remote Nodes Management
    //===================================================================
    uint64_t least_register_mem_size = 1 * GiB;
    //===================================================================

    double max_local_used = 0.98;

    bool local_only = false;

    SafeConfig(int argc, char** argv);
    ~SafeConfig(){};
    DISALLOW_COPY_AND_MOVE(SafeConfig);

private:
    void add_options();
    void add_option(char short_name, std::string long_name, std::string desc, bool has_arg, int no);
    void do_option(int i, std::string cur_arg);
    void do_help();
    void check_options();
    std::vector<Option> options;
};

}

#endif // SAFE_CONFIG_HH