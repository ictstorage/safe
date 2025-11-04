#include "api/api.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/evicting.hh"
#include "mm/filtering.hh"
#include "mm/global_slab_cache.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "mm/sizemap.hh"
#include "mm/mm.hh"
#include "net/net_resource.hh"
#include "net/rc.hh"
#include "safe_config.hh"
#include "swap/ec_stripe.hh"
#include "mm/rm_cmpc.hh"
#include <chrono>
#include <climits>
#include <mutex>
#include <pthread.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace safe {

static uint32_t object_allocation_timeout;
// Constructed in safe_init
// Release after program exit
static SafeConfig *config;
std::vector<std::thread> filtering_threads;
std::vector<std::thread> evicting_threads;
std::vector<std::thread> rm_compact_threads;
bool local_only = false;

std::mutex rc_init_lock;
uint64_t max_cache_size_per_size_class = 256 * KiB;

void safe_init(int argc, char **argv) {
    config = new SafeConfig(argc, argv);

    max_cache_size_per_size_class = config->max_cache_size_per_size_class;
    mm::global_slab_cache.set_min_evicting_size_class(config->min_evicting_size);
    granularity_ = config->granularity;
    if (config->remote_memory_defrag) {
        safe::set_hole_on_swapping = false;
    } else {
        safe::set_hole_on_swapping = true;
    }
    set_degraded_read_mode(config->degraded_mode, config->failure_node_id);

    if (config->degraded_mode) {
        ec::ec_init(config->failure_node_id);
    } else {
        ec::ec_init();
    }

    local_only = config->local_only;
    if (!local_only) {
        net::GlobalNetResource::g_init();
    }

    object_allocation_timeout = config->object_allocation_timeout;

    auto l_capacity = config->max_pages_usage_local;

    // Create PageHeap
    if (local_only) {
        mm::l_pageheap = new mm::PageHeap(l_capacity, config->max_small_slab_pages, config->least_mmap_pages, true);
    } else {
        mm::l_pageheap = new mm::PageHeap(l_capacity, config->max_small_slab_pages, config->least_mmap_pages);
    }
    if (!local_only) {
        int remote_nodes_num = net::g_net_res->remote_ips.size();
        auto r_capacity_per_node= config->max_pages_usage_remote / remote_nodes_num;
        if (config->least_register_mem_size % mm::page_size_ != 0) {
            DEBUG_PANIC("Least register memory size should be multiple of page size");
        }
        for (int i = 0; i < remote_nodes_num; i++) {
            mm::r_pageheaps.push_back(new mm::PageHeap(r_capacity_per_node, config->max_small_slab_pages, config->least_register_mem_size / mm::page_size_, false, i));
        }
    }

    global_pointer_init(test_config.thread_num);
    mm::global_init_evicting(config->evict_threads_num, config->min_evicting_size, config->border_size);
    mm::rm_cmpc_init(config->border_size);
    mm::init_slab_map();

    // Start filtering threads
    for (int i = 0; i < config->filtering_threads_num; i++) {
        filtering_threads.push_back(std::thread(mm::Filtering::filtering_execute, config->interval_us, config->min_evicting_size));
        if (i == 0) {
            // Wait for fisrt RC to be initialized
            usleep(500000);
        }
    }

    // Start evicting thread
    if (!local_only) {
        for (int i = 0; i < config->evict_threads_num; i++) {
            evicting_threads.push_back(std::thread(mm::Evicting::evicting_execute));
        }
    }

    // Start remote memory compaction thread
    if (config->remote_memory_compaction) {
        common::info("Remote memory compaction enabled, threads num: %d", config->remote_compaction_threads_num);
        for (int i = 0; i < config->remote_compaction_threads_num; i++) {
            rm_compact_threads.push_back(std::thread(mm::RemoteMemoryCompaction::remote_memory_compaction_execute, mm::r_pageheaps.data(), config->remote_memory_defrag));
        }
    }
}

void safe_exit() {
    mm::Filtering::terminate();
    for (auto &t : filtering_threads) {
        t.join();
    }

    mm::Evicting::terminate();
    for (auto &t : evicting_threads) {
        t.join();
    }

    mm::RemoteMemoryCompaction::terminate();
    for (auto &t : rm_compact_threads) {
        t.join();
    }

    delete config;
    delete mm::l_pageheap;
    if (!local_only) {
        for (auto &pageheap : mm::r_pageheaps) {
            delete pageheap;
        }

        net::GlobalNetResource::g_destroy();
    }
}

size_t safe_get_capacity() {
    auto capacity = mm::l_pageheap->get_capacity();
    for (auto &pageheap : mm::r_pageheaps) {
        capacity += pageheap->get_capacity();
    }
    return capacity;
}

RemotablePointer *salloc(size_t size) {
    // TODO: Allocate objects larger than 256KiB
    if (size > mm::size_map.class_to_size(mm::size_map.get_size_class_num() - 1)) {
        DEBUG_PANIC("Object size larger than 256KiB");
        common::error("Object size larger than 256KiB");
    }
    // if (size > 8 * KiB) {
    //     if (size % 8 * KiB) {
    //         size = ((size / (8 * KiB)) + 1) * 8 * KiB;
    //     }
    // }
    uint32_t size_class = mm::size_map.get_size_class(size);
    DEBUG_ASSERT(size_class < mm::size_map.get_size_class_num(), "Size class out of range");
    if (size_class == 40) {
        size_class = 41;
    } else if (size_class == 38) {
        size_class = 39;
    } else if (size_class == 34) {
        size_class = 35;
    } else if (size_class == 49) {
        size_class = 47;
    } else if (size_class == 69) {
        size_class = 70;
    } else if (size_class == 60 || size_class == 61) {
        size_class = 62;
    } else if (size_class == 53) {
        size_class = 54;
    }
    // if (size_class > 47 && size_class < 54) {
    //     size_class = 54;
    // } else if (size_class > 54 && size_class < 58) {
    //     size_class = 58;
    // }
    auto start= std::chrono::system_clock::now();
    int try_count = 0;
    while(true){
        try_count++;
        if (try_count % 100 == 0) {
            auto cur = std::chrono::system_clock::now();
            auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(cur - start);
            if (duration.count() > object_allocation_timeout) {
                common::error("Failed to allocate object, duration: %ld, size: %ld", duration.count(), size);
                DEBUG_PANIC("Failed to allocate object");
            }
        }

        void *obj = mm::l_thread_slab_cache->allocate_object(size_class);
        if (obj == nullptr) {
            continue;
        } else {
            return new RemotablePointer(obj, size_class);
        }
    }
}

void *sdereference(RemotablePointer *rp) {
    return rp->dereference(object_allocation_timeout);
}

void scancel_dereference(RemotablePointer *rp) {
    rp->cancel_dereference();
}

void sfree(RemotablePointer *rp) {
    delete rp;
}

void safe_mutator_register(int runtime) {
    mm::l_thread_slab_cache = new mm::ThreadSlabCache(mm::size_map.get_size_class_num(), mm::l_pageheap, max_cache_size_per_size_class);

    if (!local_only) {
        net::tl_net_res = new net::ThreadLocalNetResource();
        // Setup RC to remote nodes
        safe::rc_init_lock.lock();
        for (int i = 0; i < net::g_net_res->remote_ips.size(); i++) {
            if (net::g_net_res->first_connection[i] != nullptr) {
                net::ReliableConnection *existing_rc = const_cast<net::ReliableConnection *>(net::g_net_res->first_connection[i]);
                net::ReliableConnection *rc = new net::ReliableConnection(net::g_net_res->send_wr_depth,
                    net::g_net_res->recv_wr_depth, net::g_net_res->sge_num, net::g_net_res->sge_num,
                    net::g_net_res->get_pd(), net::tl_net_res->send_cq, net::tl_net_res->recv_cq, existing_rc);
                net::tl_net_res->rcs.push_back(rc);
            } else {
                net::ReliableConnection *rc = new net::ReliableConnection(net::g_net_res->send_wr_depth,
                    net::g_net_res->recv_wr_depth, net::g_net_res->sge_num, net::g_net_res->sge_num,
                    net::g_net_res->get_pd(), net::tl_net_res->send_cq, net::tl_net_res->recv_cq, net::g_net_res->remote_ips[i]);
                net::tl_net_res->rcs.push_back(rc);
                DEBUG_ASSERT(net::g_net_res->first_connection[i] != nullptr, "First connection should be created now");
            }
        }
        safe::rc_init_lock.unlock();
        if (!runtime) {
            swap_in_init();
        }
    }
}

void safe_mutator_unregister() {
    delete mm::l_thread_slab_cache;
    if (!local_only) {
        delete net::tl_net_res;
    }
}

void report_memory_statistics() {
    mm::report_memory_statistics();
}

} // namespace safe
