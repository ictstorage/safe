// Description: Test program for remote slab fetch.
// Create pointers pointing to remote object and fetch them.

#include "api/api.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/page.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include "mm/mm.hh"
#include "net/net_resource.hh"
#include "safe_config.hh"
#include <chrono>
#include <cstdint>
#include <mutex>
#include <pthread.h>
#include <random>
#include <thread>
#include <unistd.h>
#include <vector>

// Generate uint64_t random number.
std::atomic<uint64_t> memory_usage(0);
std::mt19937_64 *gen;
std::uniform_int_distribution<uint64_t> *dist;
std::vector<safe::RemotablePointer *> g_pointers;
std::mutex g_mutex;
std::atomic<uint64_t> g_fetched_object_amount(0);

void fetch_remote_object(int idx, int td_num) {
    // common::info("Thread %d start to fetch remote object, thread count %d", idx, td_num);
    safe::safe_mutator_register();
    auto start_idx = idx;
    for (int i = start_idx; i < g_pointers.size(); i += td_num) {
        auto rp = g_pointers[i];
        auto obj = rp->dereference();
        if (obj == nullptr) {
            DEBUG_PANIC("Failed to dereference");
        }
        // Check the object content.
        uint64_t content = *(uint64_t *)obj;
        if (content != (uint64_t)rp) {
            DEBUG_PANIC("Object content is not equal to RemotablePointer");
        }
        rp->cancel_dereference();
        g_fetched_object_amount.fetch_add(mm::size_map.class_to_size(rp->get_size_class()));
        static int c = 0;
        if (idx == 0 && g_fetched_object_amount.load() > c * 512 * MiB) {
            common::info("Fetched object amount: %lu", g_fetched_object_amount.load());
            c++;
        }
    }
    safe::safe_mutator_unregister();
}

void create_object_func(int id) {
    safe::safe_mutator_register();
    std::vector<safe::RemotablePointer *> pointers;
    auto start = std::chrono::high_resolution_clock::now();
    std::chrono::seconds r_alloc_duration(0);
    std::chrono::microseconds r_alloc_delta(0);
    std::chrono::seconds l_alloc_duration(0);
    std::chrono::microseconds l_alloc_delta(0);
    std::chrono::seconds transfer_duration(0);
    std::chrono::microseconds transfer_delta(0);
    std::chrono::seconds release_duration(0);
    std::chrono::microseconds release_delta(0);
    while (memory_usage.load() < 20 * GiB) {
        auto start_r_alloc = std::chrono::high_resolution_clock::now();
        auto size_class = dist->operator()(*gen) % mm::size_map.get_size_class_num();
        auto slab_page_num = mm::size_map.class_to_pages(size_class);
        auto r_slab = mm::r_pageheaps[0]->allocate_slab(slab_page_num);
        if (r_slab == nullptr) {
            DEBUG_PANIC("Failed to allocate remote slab");
        }
        r_slab->set_size_class(size_class);
        DEBUG_ASSERT(r_slab->get_node_id() == 0, "Node id should be 0");
        DEBUG_ASSERT(r_slab->get_stat() == mm::REMOTE, "Slab status should be REMOTE");
        auto r_slab_id = mm::get_new_remote_slab_id();

        auto end_r_alloc = std::chrono::high_resolution_clock::now();
        r_alloc_delta += std::chrono::duration_cast<std::chrono::microseconds>(end_r_alloc - start_r_alloc);
        // if r_alloc_delta > 5s, add delta to r_alloc_duration.
        if (r_alloc_delta.count() > 5000000) {
            r_alloc_duration += std::chrono::duration_cast<std::chrono::seconds>(r_alloc_delta);
            r_alloc_delta = std::chrono::microseconds(0);
        }

        // Create a local slab to store the object, and transfer the object to the remote slab later.
        auto start_l_alloc = std::chrono::high_resolution_clock::now();
        auto l_slab = mm::l_pageheap->allocate_slab(slab_page_num);
        l_slab->set_size_class(size_class);

        // Create objects in the slab.
        auto obj_size = mm::size_map.class_to_size(size_class);
        auto obj_num = mm::size_map.get_object_num_per_slab(size_class);
        auto start_idx = pointers.size();
        for (uint32_t i = 0; i < obj_num; i++) {
            auto obj = (uint64_t)l_slab->get_start_addr() + i * obj_size;
            auto rp = new safe::RemotablePointer((void *)obj, size_class);
            // Need to erase the pointer from reverse_pointer_map.
            // Because in this test we set pointer pointing to remote object directly.
            // So we need to erase the pointer from reverse_pointer_map.
            // You don't need to do this in normal usage.
            pthread_spin_lock(&safe::reverse_pointer_map_lock);
            safe::reverse_pointer_map.erase((void *)obj);
            pthread_spin_unlock(&safe::reverse_pointer_map_lock);

            pointers.push_back(rp);
            uint64_t pointer_content = 0;
            // Set the object slot to the slab id.
            pointer_content = safe::RemotablePointer::set_slab_id(pointer_content, r_slab_id);
            // Set the object slot to the object slot.
            pointer_content = safe::RemotablePointer::set_object_slot(pointer_content, i);
            auto res = rp->cas_pointer(rp->load_pointer(), pointer_content);
            if (!res) {
                DEBUG_PANIC("Failed to set pointer content");
            }
            // Add it to reverse_pointer_map.
            pthread_spin_lock(&safe::reverse_pointer_map_lock);
            auto key = (r_slab_id << 13) | i;
            safe::remote_reverse_pointer_map[key] = rp;
            pthread_spin_unlock(&safe::reverse_pointer_map_lock);
        }
        memory_usage.fetch_add(slab_page_num * mm::page_size_);
        // Set all object content to pointer of RemotablePointer.
        for (uint32_t i = 0; i < obj_num; i++) {
            auto obj = (uint64_t)l_slab->get_start_addr() + i * obj_size;
            auto rp = pointers[start_idx + i];
            *(uint64_t *)obj = (uint64_t)rp;
        }
        auto end_l_alloc = std::chrono::high_resolution_clock::now();
        l_alloc_delta += std::chrono::duration_cast<std::chrono::microseconds>(end_l_alloc - start_l_alloc);
        // if alloc_delta > 5s, add delta to alloc_duration.
        if (l_alloc_delta.count() > 5000000) {
            l_alloc_duration += std::chrono::duration_cast<std::chrono::seconds>(l_alloc_delta);
            l_alloc_delta = std::chrono::microseconds(0);
        }


        // Transfer the slab to remote node.
        auto start_transfer = std::chrono::high_resolution_clock::now();
        mm::add_slab_to_map(r_slab_id, r_slab);

        auto rc = net::tl_net_res->rcs[0];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)l_slab->get_start_addr();
        sge.length = slab_page_num * mm::page_size_;
        sge.lkey = l_slab->lkey;
        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.wr_id = net::tl_net_res->next_wr_id++;
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)r_slab->get_start_addr();
        wr.wr.rdma.rkey = r_slab->rkey;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            DEBUG_PANIC("Failed to post send request");
        }
        ibv_wc wc;
        int poll_result;
        do {
            poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc);
        } while (poll_result == 0);
        if (poll_result < 0) {
            DEBUG_PANIC("Failed to poll send cq");
        }
        if (wc.status != IBV_WC_SUCCESS) {
            common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wc.status));
            exit(1);
        }
        net::tl_net_res->wrid_to_rc.erase(wc.wr_id);
        auto end_transfer = std::chrono::high_resolution_clock::now();
        transfer_delta += std::chrono::duration_cast<std::chrono::microseconds>(end_transfer - start_transfer);
        // if transfer_delta > 5s, add delta to transfer_duration.
        if (transfer_delta.count() > 5000000) {
            transfer_duration += std::chrono::duration_cast<std::chrono::seconds>(transfer_delta);
            transfer_delta = std::chrono::microseconds(0);
        }

        auto start_release = std::chrono::high_resolution_clock::now();
        mm::l_pageheap->release_slab(l_slab);
        auto end_release = std::chrono::high_resolution_clock::now();
        release_delta += std::chrono::duration_cast<std::chrono::microseconds>(end_release - start_release);
        // if release_delta > 5s, add delta to release_duration.
        if (release_delta.count() > 5000000) {
            release_duration += std::chrono::duration_cast<std::chrono::seconds>(release_delta);
            release_delta = std::chrono::microseconds(0);
        }
        // Print the generated object amount every 1GiB.
        static int c = 1;
        if (id == 0 && memory_usage.load() > c * GiB) {
            auto end = std::chrono::high_resolution_clock::now();
            auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
            // Get bandwidth in MiB/s.
            auto bandwidth = (double)memory_usage.load() / duration.count() * 1000000 / MiB;
            common::info("Generated object amount: %lu", memory_usage.load());
            common::info("Bandwidth: %.2f MiB/s", bandwidth);
            common::info("Remote allocation duration: %lu s %lu us", r_alloc_duration.count(), r_alloc_delta.count());
            common::info("Local allocation duration: %lu s %lu us", l_alloc_duration.count(), l_alloc_delta.count());
            common::info("Transfer duration: %lu s %lu us", transfer_duration.count(), transfer_delta.count());
            common::info("Release duration: %lu s %lu us", release_duration.count(), release_delta.count());
            c ++;
        }
    }
    safe::safe_mutator_unregister();
    std::lock_guard<std::mutex> lock(g_mutex);
    g_pointers.insert(g_pointers.end(), pointers.begin(), pointers.end());
}

int main(int argc, char **argv) {
    std::random_device rd;
    gen = new std::mt19937_64(rd());
    safe::safe_init(argc, argv);
    dist = new std::uniform_int_distribution<uint64_t>(0, safe::safe_get_capacity());

    safe::safe_mutator_register();

    auto test_thread_num = safe::test_config.thread_num;

    // Start threads to create objects.
    std::vector<std::thread> threads;
    for (int i = 0; i < 1; i++) {
        threads.push_back(std::thread(create_object_func, i));
    }
    for (auto &t : threads) {
        t.join();
    }
    threads.clear();
    common::info("Objects created");

    for (int i = 0; i < test_thread_num; i++) {
        threads.push_back(std::thread(fetch_remote_object, i, test_thread_num));
    }
    for (auto &t : threads) {
        t.join();
    }
    safe::safe_mutator_unregister();
    safe::safe_exit();
    common::info("Test passed");
    return 0;
}

