// Description: Test program for remote slab fetch.
// Create pointers pointing to remote object and fetch them.

#include "api/api.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "mm/page.hh"
#include "mm/sizemap.hh"
#include "mm/slab.hh"
#include "mm/mm.hh"
#include "net/net_resource.hh"
#include <cstdint>
#include <mutex>
#include <random>
#include <vector>

// Generate uint64_t random number.
std::atomic<uint64_t> memory_usage(0);
std::mt19937_64 *gen;
std::uniform_int_distribution<uint64_t> *dist;
std::vector<safe::RemotablePointer *> g_pointers;
std::mutex g_mutex;

void fetch_remote_object(int idx, int td_num) {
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
    }
    safe::safe_mutator_unregister();
}

void create_object_func() {
    safe::safe_mutator_register();
    uint64_t generated_object_amount = 0;
    std::vector<safe::RemotablePointer *> pointers;
    while (generated_object_amount < 50 * GiB) {
        // Register 256MiB memory, use 256MiB as the mmap granularity in MN.
        auto size_class = dist->operator()(*gen) % mm::size_map.get_size_class_num();
        auto slab_size = mm::size_map.class_to_size(size_class);
        mm::Slab *r_slab = nullptr;
        // r_slab = r_pageheaps[0]->allocate_slab(slab_size);
        r_slab->set_size_class(size_class);
        r_slab->set_stat(mm::SlabStatus::REMOTE);
        r_slab->set_node_id(0);
        auto r_slab_id = mm::get_new_remote_slab_id();

        // Create a local slab to store the object, and transfer the object to the remote slab later.
        auto l_slab = mm::l_pageheap->allocate_slab(slab_size);
        l_slab->set_size_class(size_class);
        l_slab->set_node_id(-1);
        l_slab->set_stat(mm::SlabStatus::THREAD_LOCAL);

        // Create objects in the slab.
        auto obj_size = mm::size_map.class_to_size(size_class);
        auto obj_num = slab_size / obj_size;
        auto start_idx = pointers.size();
        for (uint32_t i = 0; i < obj_num; i++) {
            auto obj = (uint64_t)l_slab->get_start_addr() + i * obj_size;
            auto rp = new safe::RemotablePointer((void *)obj, size_class);
            pointers.push_back(rp);
            generated_object_amount += obj_size;
            uint64_t pointer_content = 0;
            // Set the object slot to the slab id.
            pointer_content = safe::RemotablePointer::set_slab_id(pointer_content, r_slab_id);
            // Set the object slot to the object slot.
            pointer_content = safe::RemotablePointer::set_object_slot(pointer_content, i);
            auto res = rp->cas_pointer(rp->load_pointer(), pointer_content);
            if (!res) {
                DEBUG_PANIC("Failed to set pointer content");
            }
        }
        // Set all object content to pointer of RemotablePointer.
        for (uint32_t i = 0; i < obj_num; i++) {
            auto obj = (uint64_t)l_slab->get_start_addr() + i * obj_size;
            auto rp = pointers[start_idx + i];
            *(uint64_t *)obj = (uint64_t)rp;
        }

        // Transfer the slab to remote node.
        mm::add_slab_to_map(r_slab_id, r_slab);

        auto rc = net::tl_net_res->rcs[0];
        ibv_qp *qp = rc->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)l_slab->get_start_addr();
        sge.length = slab_size;
        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.wr_id = net::tl_net_res->next_wr_id++;
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)r_slab->get_start_addr();
        // wr.wr.rdma.rkey = r_slab->get_mr()->rkey;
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
        mm::l_pageheap->release_slab(l_slab);
    }
    safe::safe_mutator_unregister();
    std::lock_guard<std::mutex> lock(g_mutex);
    g_pointers.insert(g_pointers.end(), pointers.begin(), pointers.end());
}

int main() {
    auto rd = std::random_device();
    gen = new std::mt19937_64(rd());
    safe::safe_init(0, nullptr);
    dist = new std::uniform_int_distribution<uint64_t>(0, safe::safe_get_capacity());
    safe::safe_exit();
    return 0;
}

