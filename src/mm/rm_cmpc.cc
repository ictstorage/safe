#include "mm/rm_cmpc.hh"
#include "api/api.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "mm/remote_slabs_list.hh"
#include "mm/sizemap.hh"
#include "mm/mm.hh"
#include "mm/slab.hh"
#include "mn/mn_calc.hh"
#include "mn/mn_runtime.hh"
#include "net/net_resource.hh"
#include "swap/ec_stripe.hh"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <isa-l/gf_vect_mul.h>
#include <memory>
#include <mutex>
#include <queue>
#include <unistd.h>
#include <vector>
#include "common/mem_op.hh"

namespace mm {

/* Global variables */
volatile int remote_memory_compaction_stop = 0; // Flag to stop remote memory compaction thread
volatile int remote_memory_get_gc_overhead = 0;
bool default_release = false;
std::atomic<int> get_gc_overhead_lock{0};
std::atomic<uint64_t> remote_memory_compaction_amount{0};
std::atomic<uint64_t> debug_rma_used{0};
std::atomic<uint64_t> debug_remote_memory_gc{0};
uint64_t get_remote_memory_compaction_amount() {
    return remote_memory_compaction_amount.load();
}
uint64_t debug_get_remote_memory_gc() {
    return debug_remote_memory_gc.load();
}
std::atomic<uint64_t> network_used{0};
std::atomic<uint64_t> debug_find_mergable_time{0};
std::atomic<uint64_t> debug_merge_time{0};
std::atomic<uint64_t> debug_lock_time{0};
std::atomic<uint64_t> debug_defrag{0};
std::atomic<uint64_t> debug_loop{0};
std::atomic<uint64_t> debug_release{0};
std::atomic<uint64_t> debug_merge_defrag{0};
// thread_local uint64_t loop_time = 0;
// thread_local uint64_t find_time = 0;
// thread_local uint64_t merge_time = 0;
std::atomic<uint64_t> debug_total{0};
std::atomic<uint64_t> merge_read{0};
std::atomic<uint64_t> merge_cpy{0};
std::atomic<uint64_t> merge_write{0};
std::atomic<uint64_t> merge_update{0};
std::atomic<uint64_t> merge_release{0};
std::atomic<uint64_t> merge_add{0};

/* Thread local variables */
thread_local RemoteMemoryCompaction *remote_memory_compaction_instance = nullptr;
thread_local int buffer_num = 0; // for debugging, to track buffer usage
struct ReleaseSlab{
    int node_id;
    Slab *slab;
};
thread_local std::queue<ReleaseSlab> release_slabs;
void release_one_slab() {
    if (release_slabs.empty()) {
        return;
    }
    auto rs = release_slabs.front();
    release_slabs.pop();
    r_pageheaps[rs.node_id]->release_slab(rs.slab);
}

void add_release_slabs(int node_id, Slab *slab) {
    if (release_slabs.size() < 16) {
        release_slabs.push({node_id, slab});
    } else {
        release_one_slab();
        release_slabs.push({node_id, slab});
    }
}

int cmpt_border_size_class_ = 1000;
void set_border_size_class(int border_size) {
    auto largest_size_class = size_map.get_size_class_num() - 1;
    auto largest_size = size_map.class_to_size(largest_size_class);
    if (border_size > largest_size) {
        cmpt_border_size_class_ = largest_size_class + 1;
    } else {
        cmpt_border_size_class_ = size_map.get_size_class(border_size);
    }
}
static inline int coding_method_rm(int size_class) {
    if (size_class < cmpt_border_size_class_) {
        return 1;
    }
    // return CodingMethod::SELF_CODING;
    return 0;
}

void rm_cmpc_init(int border_size) {
    set_border_size_class(border_size);
}


RemoteMemoryCompaction::RemoteMemoryCompaction(PageHeap **remote_pageheaps) {
    DEBUG_ASSERT(remote_pageheaps, "Remote page heaps should not be null");
    for (int i = 0; i < ec::ec_m; i++) {
	    DEBUG_ASSERT(remote_pageheaps[i], "Remote page heap should not be null");
        remote_pageheaps_.push_back(remote_pageheaps[i]);
    }
    for (int i = 0; i < max_buffer_slabs_; i ++) {
        auto page_num = mm::size_map.class_to_pages(mm::size_map.get_size_class_num() - 1);
        auto slab = l_pageheap->allocate_slab(page_num);
        if (slab == nullptr) {
            common::error("Failed to allocate slab for remote memory compaction buffer");
            DEBUG_PANIC("Failed to allocate slab for remote memory compaction buffer");
            exit(1);
        }
        buffer_slabs.push(slab);
        buffer_num++;
    }

    for (int i = 0; i < ec::ec_m; i++) {
        for (int j = 0; j < ec::ec_p; j++) {
            remote_buffer[i][j] = remote_pageheaps_[i]->allocate_slab(256);
        }
    }
}
RemoteMemoryCompaction::~RemoteMemoryCompaction() {
}

void RemoteMemoryCompaction::get_gc_overhead() {
    remote_memory_get_gc_overhead = 1;
    remote_memory_compaction_stop = 1;
}

void RemoteMemoryCompaction::terminate() {
    remote_memory_compaction_stop = 1;
}

uint64_t RemoteMemoryCompaction::get_mn_gc_overhead(int node_id) {
    // Add a recv request
    ibv_sge recv_sge;
    ibv_recv_wr recv_wr, *bad_recv_wr = nullptr;

    memset(&recv_sge, 0, sizeof(recv_sge));
    memset(&recv_wr, 0, sizeof(recv_wr));
    auto rc = net::tl_net_res->rcs[node_id];
    auto qp = rc->get_qp();

    recv_sge.addr = (uintptr_t)rc->get_recv_buf();
    recv_sge.length = rc->get_buffer_size();
    recv_sge.lkey = rc->get_recv_mr()->lkey;

    recv_wr.wr_id = net::tl_net_res->next_wr_id++;
    recv_wr.sg_list = &recv_sge;
    recv_wr.num_sge = 1;

    if (ibv_post_recv(qp, &recv_wr, &bad_recv_wr)) {
        common::error("Failed to post receive request");
        exit(1);
    }

    // Send a task to remote node
    MNTask task{};
    task.task_type = MNTaskType::GCOverhead;
    auto send_buf = rc->get_send_buf();
    memcpy(send_buf, &task, sizeof(task));
    ibv_sge send_sge;
    ibv_send_wr send_wr, *bad_send_wr = nullptr;

    memset(&send_sge, 0, sizeof(send_sge));
    memset(&send_wr, 0, sizeof(send_wr));

    send_sge.addr = (uintptr_t)send_buf;
    send_sge.length = sizeof(task);
    send_sge.lkey = rc->get_send_mr()->lkey;

    send_wr.wr_id = net::tl_net_res->next_wr_id++;
    send_wr.sg_list = &send_sge;
    send_wr.num_sge = 1;
    send_wr.opcode = IBV_WR_SEND;
    send_wr.send_flags = IBV_SEND_SIGNALED;

    if (ibv_post_send(qp, &send_wr, &bad_send_wr)) {
        common::error("Failed to post send request");
        exit(1);
    }

    // Poll send_cq for completion
    ibv_wc wc;
    while (ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc) == 0);
    net::tl_net_res->wrid_to_rc.erase(wc.wr_id);
    if (wc.status != IBV_WC_SUCCESS) {
        common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wc.status));
        exit(1);
    }

    if (wc.opcode != IBV_WC_SEND) {
        common::error("Unexpected opcode %d", wc.opcode);
        common::error("Req : ID %lu", wc.wr_id);
        DEBUG_PANIC("Unexpected opcode");
    }

    // Poll recv_cq for completion
    while (ibv_poll_cq(net::tl_net_res->recv_cq, 1, &wc) == 0);
    net::tl_net_res->wrid_to_rc.erase(wc.wr_id);
    if (wc.status != IBV_WC_SUCCESS) {
        common::error("Failed to receive memory request, wc status: %s", ibv_wc_status_str(wc.status));
        exit(1);
    }

    if (wc.opcode != IBV_WC_RECV) {
        common::error("Unexpected wc opcode %d", wc.opcode);
        DEBUG_PANIC("Unexpected wc opcode");
    }

    // Get remote memory address
    MNReply reply = *(MNReply *)rc->get_recv_buf();
    return reply.gc_overhead.cpu_usage;
}

void RemoteMemoryCompaction::remote_memory_compaction_execute(PageHeap **remote_pageheaps, bool defrag) {
    safe::safe_mutator_register(1);
    remote_memory_compaction_instance = new RemoteMemoryCompaction(remote_pageheaps);
    remote_memory_compaction_instance->defrag_ = defrag;
    int size_class_num = mm::size_map.get_size_class_num();
    while (remote_memory_compaction_stop == 0) {
        auto start_time = std::chrono::system_clock::now();
        uint64_t amount_ = 0;
        for (int i = 0; i < size_class_num; i++) {
            if (remote_memory_compaction_stop) {
                safe::safe_mutator_unregister();
                return;
            }
            if (remote_memory_compaction_instance->defrag_) {
                auto start_defrag= std::chrono::system_clock::now();
                auto compacted_and_defraged = remote_memory_compaction_instance->remote_memory_compact_and_defrag(i);
                auto end_defrag= std::chrono::system_clock::now();
                auto defrag_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_defrag - start_defrag);
                debug_defrag += defrag_duration.count();
                if (compacted_and_defraged > 0) {
                    // common::info("Remote memory compaction and defrag for size class %d, amount: %lu", i, compacted_and_defraged);
                }
                amount_ += compacted_and_defraged;
            } else {
                amount_ += remote_memory_compaction_instance->remote_memory_compact(i);
            }
            if (remote_memory_compaction_stop) {
                break;
            }
        }
        if (amount_ < 1 * MiB) {
            // Sleep for 1s, used for debug
            // usleep(5 * 1000 * 1000);
        }
        auto end_time = std::chrono::system_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_time - start_time);
        debug_total += duration.count();
    }

    // Get remote gc overhead
    if (remote_memory_get_gc_overhead) {
        int expected = 0;
        auto res = get_gc_overhead_lock.compare_exchange_strong(expected, 1);
        if (res) {
            uint64_t cpu_time_on_gc = 0;
            for (int i = 0; i < ec::ec_m; i ++) {
                cpu_time_on_gc += remote_memory_compaction_instance->get_mn_gc_overhead(i);
            }
            common::info("[GC] CPU time: %lu, Network BW Usage: %lu, GC Perf: %lu", cpu_time_on_gc, network_used.load(), get_remote_memory_compaction_amount());
        }
        // common::info("Loop: %lu, Find: %lu, Merge: %lu", loop_time / 1000 / 1000 / 1000, find_time / 1000 /1000 / 1000, merge_time / 1000 / 1000 / 1000);
    }
}

void RemoteMemoryCompaction::release_stripe_directly(ec::SlabStripe *stripe) {
    // Assert that the stripe is empty
    DEBUG_ASSERT(stripe, "Stripe should not be null");
    DEBUG_ASSERT(stripe->get_holes() == 0, "Stripe should be empty before releasing");
    for (int i = 0; i < ec::ec_m; i++) {
        auto slab = stripe->get_slab(i);
        DEBUG_ASSERT(slab != nullptr, "Slab should not be null in stripe");
        // Release the slab directly
        int node_id = slab->get_node_id();
        DEBUG_ASSERT(node_id >= 0 && node_id < ec::ec_m, "Node ID should be valid");
        if (i < ec::ec_k) {
            // remote_slabs_manager->remove_slab(slab);
            // common::info("Release slab directly %lu", slab->get_slab_id());
        }
        remote_pageheaps_[node_id]->release_slab(slab);
        remote_memory_compaction_amount += slab->get_num_pages() * mm::page_size_;
    }
    delete stripe; // Delete the stripe object
}

void post_recv_from_parity(int *parity_nodes_id) {
    for (int i = 0; i < ec::ec_p; i ++) {
        auto rc = net::tl_net_res->rcs[parity_nodes_id[i]];
        auto qp = rc->get_qp();
        ibv_sge recv_sge;
        ibv_recv_wr recv_wr, *bad_recv_wr = nullptr;

        memset(&recv_sge, 0, sizeof(recv_sge));
        memset(&recv_wr, 0, sizeof(recv_wr));

        recv_sge.addr = (uintptr_t)rc->get_recv_buf();
        recv_sge.length = rc->get_buffer_size();
        recv_sge.lkey = rc->get_recv_mr()->lkey;

        recv_wr.wr_id = net::tl_net_res->next_wr_id++;
        recv_wr.sg_list = &recv_sge;
        recv_wr.num_sge = 1;

        if (ibv_post_recv(qp, &recv_wr, &bad_recv_wr)) {
            common::error("Failed to post receive request");
            exit(1);
        }
    }

}
void RemoteMemoryCompaction::send_merge_rpc(int node_id, MergeRPC merge_rpc) {
    MNTask mn_task{};
    mn_task.task_type = MNTaskType::Merge;
    for (int i = 0; i < ec::ec_p; i ++) {
        merge_rpc.buffers[i] = (uint64_t)remote_buffer[node_id][i]->get_start_addr();
        merge_rpc.lkey[i] = remote_buffer[node_id][i]->lkey;
        merge_rpc.buffer_on_parity[i] = (uint64_t)remote_buffer[i + ec::ec_k][0]->get_start_addr();
        merge_rpc.rkey[i] = (uint64_t)remote_buffer[i + ec::ec_k][0]->rkey;
    }
    memcpy(&mn_task.merge_rpc, &merge_rpc, sizeof(merge_rpc));

    // Send RPC request to remote node
    auto rc = net::tl_net_res->rcs[node_id];
    auto qp = rc->get_qp();
    memcpy(rc->get_send_buf(), &mn_task, sizeof(mn_task));
    ibv_sge send_sge;
    ibv_send_wr send_wr, *bad_send_wr = nullptr;

    memset(&send_sge, 0, sizeof(send_sge));
    memset(&send_wr, 0, sizeof(send_wr));

    send_sge.addr = (uintptr_t)rc->get_send_buf();
    send_sge.length = sizeof(mn_task);
    send_sge.lkey = rc->get_send_mr()->lkey;

    send_wr.wr_id = net::tl_net_res->next_wr_id++;
    send_wr.sg_list = &send_sge;
    send_wr.num_sge = 1;
    send_wr.opcode = IBV_WR_SEND;
    send_wr.send_flags = IBV_SEND_SIGNALED;

    if (ibv_post_send(qp, &send_wr, &bad_send_wr)) {
        common::error("Failed to post send request");
        exit(1);
    }

    // Poll send cq for completion
    ibv_wc wc;
    while (ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc) == 0);
    if (wc.status != IBV_WC_SUCCESS) {
        common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wc.status));
        exit(1);
    }

    if (wc.opcode != IBV_WC_SEND) {
        common::error("Unexpected opcode %d", wc.opcode);
        DEBUG_PANIC("Unexpected opcode");
    }
}

CalcDeltaContext RemoteMemoryCompaction::calc_delta_remote_rpc(Slab *valid_slab, Slab *hole_slab, Slab **parity_slabs, int parity_num, int hole_id, int hole_num) {
    DEBUG_ASSERT(valid_slab != nullptr && hole_slab != nullptr, "Valid slab and hole slab should not be null");
    DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
    DEBUG_ASSERT(parity_num == ec::ec_p, "Delta number should be equal to ec::ec_p");
    // RPC struct
    MNTask mn_task{};
    mn_task.task_type = MNTaskType::Calc;
    auto &task = mn_task.calc_task;
    task.type = MNCalcTaskType::CalcDelta;
    int node_id = valid_slab->get_node_id();
    int slab_size = valid_slab->get_num_pages() * mm::page_size_;
    DEBUG_ASSERT(node_id == hole_slab->get_node_id(), "Valid slab and hole slab should be on the same node");
    task.remote_compact_info.compact_info.data_node_calc_delta_info = {
        .node_id = node_id,
        .slab_size = slab_size,
        .hole_id = hole_id,
        .hole_num = hole_num,
        // Addresses of valid slab and hole slab
        .valid_slab_addr = (uint64_t)valid_slab->get_start_addr(),
        .hole_slab_addr = (uint64_t)hole_slab->get_start_addr(),
    };
    // alloc remote delta buffer
    CalcDeltaContext rmc_context;
    DeltaBufferOnDataNode delta_buffer[parity_num];
    DeltaBufferOnParityNode parity_buffer[parity_num];
    for (int i = 0; i < parity_num; i++) {
        delta_buffer[i].node_id = node_id;
        parity_buffer[i].node_id = i + ec::ec_k;
        delta_buffer[i].addr = (uint64_t)remote_buffer[node_id][i]->get_start_addr();
        DEBUG_ASSERT(delta_buffer[i].addr, "Delta Buffer not nullptr");
        delta_buffer[i].lkey = remote_buffer[node_id][i]->lkey;
        parity_buffer[i].addr = (uint64_t)remote_buffer[i + ec::ec_k][i]->get_start_addr();
        parity_buffer[i].rkey = remote_buffer[i + ec::ec_k][i]->rkey;
        DEBUG_ASSERT(parity_buffer[i].addr, "Parity Buffer not nullptr");
        rmc_context.remote_delta_buffer[i] = delta_buffer[i];
        rmc_context.remote_parity_buffer[i] = parity_buffer[i];
        task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_data_node[i] = delta_buffer[i];
        task.remote_compact_info.compact_info.data_node_calc_delta_info.delta_buffer_on_parity_node[i] = parity_buffer[i];
        task.remote_compact_info.compact_info.data_node_calc_delta_info.parity_slab_addr_on_parity_node[i] = (uint64_t)parity_slabs[i]->get_start_addr();
    }

    // Send RPC request to remote node
    auto rc = net::tl_net_res->rcs[node_id];
    auto qp = rc->get_qp();
    memcpy(rc->get_send_buf(), &mn_task, sizeof(mn_task));
    ibv_sge send_sge;
    ibv_send_wr send_wr, *bad_send_wr = nullptr;

    memset(&send_sge, 0, sizeof(send_sge));
    memset(&send_wr, 0, sizeof(send_wr));

    send_sge.addr = (uintptr_t)rc->get_send_buf();
    send_sge.length = sizeof(task);
    send_sge.lkey = rc->get_send_mr()->lkey;

    send_wr.wr_id = net::tl_net_res->next_wr_id++;
    send_wr.sg_list = &send_sge;
    send_wr.num_sge = 1;
    send_wr.opcode = IBV_WR_SEND;
    send_wr.send_flags = IBV_SEND_SIGNALED;

    if (ibv_post_send(qp, &send_wr, &bad_send_wr)) {
        common::error("Failed to post send request");
        exit(1);
    }

    // Poll send cq for completion
    ibv_wc wc;
    while (ibv_poll_cq(net::tl_net_res->send_cq, 1, &wc) == 0);
    if (wc.status != IBV_WC_SUCCESS) {
        common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wc.status));
        exit(1);
    }

    if (wc.opcode != IBV_WC_SEND) {
        common::error("Unexpected opcode %d", wc.opcode);
        DEBUG_PANIC("Unexpected opcode");
    }
    return rmc_context;
}

void ReleaseRMCContext(CalcDeltaContext &rmc_context) {
    // Release the remote delta buffer and parity buffer
    for (int i = 0; i < ec::ec_p; i++) {
        if (rmc_context.remote_delta_buffer[i].addr != 0) {
            // TODO: Release the remote delta buffer
        }
    }
}


void RemoteMemoryCompaction::calc_delta_local(Slab *valid_slab, Slab *hole_slab, void *delta_buffer) {
    // Get two slabs from buffer slabs and RMA remote slab data to buffer slab
    DEBUG_ASSERT(valid_slab != nullptr && hole_slab != nullptr, "Valid slab and hole slab should not be null");
    DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
    auto valid_buffer = buffer_slabs.front();
    buffer_slabs.pop();
    buffer_num --;
    if (buffer_slabs.empty()) {
        common::error("Buffer slabs size: %d, should not be empty", buffer_num);
        common::error("Buffer slabs size: %d, should not be empty", buffer_slabs.size());
    }
    DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
    auto hole_buffer = buffer_slabs.front();
    buffer_slabs.pop();
    buffer_num --;

    int block_size = valid_slab->get_num_pages() * mm::page_size_;

    // RMA valid slab data to valid buffer slab
    ibv_qp *qp = net::tl_net_res->rcs[valid_slab->get_node_id()]->get_qp();
    ibv_sge sge;
    memset(&sge, 0, sizeof(sge));
    sge.addr = (uint64_t)valid_buffer->get_start_addr();
    sge.length = block_size;
    sge.lkey = valid_buffer->lkey;

    ibv_send_wr wr;
    memset(&wr, 0, sizeof(wr));
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.opcode = IBV_WR_RDMA_READ;
    wr.send_flags = IBV_SEND_SIGNALED;
    wr.wr.rdma.remote_addr = (uint64_t)valid_slab->get_start_addr();
    wr.wr.rdma.rkey = valid_slab->rkey;
    ibv_send_wr *bad_wr = nullptr;
    if (ibv_post_send(qp, &wr, &bad_wr)) {
        common::error("Failed to post send request for valid slab");
        DEBUG_PANIC("Failed to post send request for valid slab");
        return;
    }
    debug_rma_used += block_size;

    // RMA hole slab data to hole buffer slab
    qp = net::tl_net_res->rcs[hole_slab->get_node_id()]->get_qp();
    memset(&sge, 0, sizeof(sge));
    sge.addr = (uint64_t)hole_buffer->get_start_addr();
    sge.length = block_size;
    sge.lkey = hole_buffer->lkey;

    memset(&wr, 0, sizeof(wr));
    wr.sg_list = &sge;
    wr.num_sge = 1;
    wr.opcode = IBV_WR_RDMA_READ;
    wr.send_flags = IBV_SEND_SIGNALED;
    wr.wr.rdma.remote_addr = (uint64_t)hole_slab->get_start_addr();
    wr.wr.rdma.rkey = hole_slab->rkey;
    if (ibv_post_send(qp, &wr, &bad_wr)) {
        common::error("Failed to post send request for valid slab");
        DEBUG_PANIC("Failed to post send request for valid slab");
        return;
    }
    debug_rma_used += block_size;

    // Poll send cq for completion
    ibv_wc wcs[2];
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < 2) {
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, 2, wcs);
        if (poll_result < 0) {
            common::error("Failed to poll send cq");
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
            complete_num++;
        }
    }

    // Calculate delta data between valid slab and hole slab
    DEBUG_ASSERT(delta_buffer != nullptr, "Delta buffer should not be null");
    for (int i = 0; i < block_size; i++) {
        // Assuming the slabs are of the same size, calculate delta data
        ((uint8_t *)delta_buffer)[i] = ((uint8_t *)valid_buffer->get_start_addr())[i] ^ ((uint8_t *)hole_buffer->get_start_addr())[i];
    }

    // Push the buffer slabs back to the queue
    buffer_slabs.push(valid_buffer);
    buffer_slabs.push(hole_buffer);
    buffer_num += 2; // Increase buffer usage count for debugging
}

// 0 for read, 1 for write
void rma_parity(Slab **parity_slabs, Slab **local_buffer, int slab_num, int read_or_write) {
    if (read_or_write != 0 && read_or_write != 1) {
        common::error("Invalid read_or_write value, should be 0 or 1");
        DEBUG_PANIC("Invalid read_or_write value, should be 0 or 1");
        return;
    }
    // Send slab_num RDMA read requests to remote nodes
    for (int i = 0; i < slab_num; i++) {
        ibv_qp *qp = net::tl_net_res->rcs[parity_slabs[i]->get_node_id()]->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uint64_t)local_buffer[i]->get_start_addr();
        sge.length = parity_slabs[i]->get_num_pages() * mm::page_size_;
        sge.lkey = local_buffer[i]->lkey;

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        if (read_or_write == 0) {
            wr.opcode = IBV_WR_RDMA_READ; // Read parity slab
        } else {
            wr.opcode = IBV_WR_RDMA_WRITE; // Write parity slab
        }
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)parity_slabs[i]->get_start_addr();
        wr.wr.rdma.rkey = parity_slabs[i]->rkey;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            common::error("Failed to post send request for valid slab");
            DEBUG_PANIC("Failed to post send request for valid slab");
            return;
        }
        debug_rma_used += parity_slabs[i]->get_num_pages() * mm::page_size_;
    }

    // Poll send cq for completion
    ibv_wc wcs[slab_num];
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < slab_num) {
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, slab_num, wcs);
        if (poll_result < 0) {
            common::error("Failed to poll send cq");
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
            complete_num++;
        }
    }
}

// Carbink's compaction reproduce
uint64_t RemoteMemoryCompaction::remote_memory_compact(int size_class) {
    // Step 0: Lock using size_class stripe list, switch to stand-by stripe list
    if(!ec::slab_stripe_lists_cc_->lock_current_size_class(size_class)) {
        return 0; // Return 0 if failed to lock
    }
    // Batch remove all empty stripes in the current size class
    uint64_t amount_ = 0;
    std::vector<ec::SlabStripe *> empty_stripes;
    ec::slab_stripe_lists_cc_->batch_remove_empty_stripes(size_class, empty_stripes);
    for (auto stripe : empty_stripes) {
        if (remote_memory_compaction_stop) {
            return amount_;
        }
        DEBUG_ASSERT(stripe != nullptr, "Stripe should not be null");
        release_stripe_directly(stripe);
        amount_ += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
    }

    if (default_release) {
        return amount_;
    }

    // Use a limit for compact to aviod GC one size class forever
    while (remote_memory_compaction_stop == 0) {
        // Step 1: Get compactable stripes
        ec::SlabStripe *stripes[2] = {nullptr, nullptr};
        auto find_res = ec::slab_stripe_lists_cc_->find_two_meshable_stripes(size_class, &stripes[0], &stripes[1]);
        if (find_res == ec::FIND_MESHABLE_STRIPE_FAILED) {
            // No more meshable stripes, break the loop
            break;
        } else if (find_res == ec::FIND_EMPTY_STRIPE) {
            // Release slabs in stripes directly
            for (auto stripe : stripes) {
                if (stripe != nullptr) {
                    // Release the stripe directly
                    release_stripe_directly(stripe);
                    amount_ += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
                }
            }
            DEBUG_ASSERT(buffer_num == max_buffer_slabs_, "Buffer slabs should be full after compaction");
            DEBUG_ASSERT(buffer_slabs.size() == max_buffer_slabs_, "Buffer slabs should be full after compaction");
            continue;
        }
        // common::info("Found two meshable stripes, stripe1: %lu, hole1: %d, stripe2: %lu, hole2: %d",
        //                 stripes[0]->get_stripe_id(),
        //                 stripes[0]->get_holes(),
        //                 stripes[1]->get_stripe_id(),
        //                 stripes[1]->get_holes());
        DEBUG_ASSERT(find_res == ec::FIND_MESHABLE_STRIPE_SUCCESS, "Find meshable stripe should be successful");
        uint8_t holes[2] = {stripes[0]->get_holes(), stripes[1]->get_holes()};
        int holes_num[2] = {ec::ec_k - __builtin_popcount(holes[0]), ec::ec_k - __builtin_popcount(holes[1])};
        if (holes[0] + holes[1] != ec::stripe_holes_mask) {
            // May be one slabs in stripe be swapped in
            // common::info("Holes in stripes are not 1111, holes: %d, %d", holes[0], holes[1]);
        }
        // Use stripe with less holes as main stripe
        // We will calculate the delta between the holes on main stripe and valid data on other stripe
        int main_stripe = (holes_num[0] < holes_num[1]) ? 0 : 1;

        // Step 2: Get delta data
        int delta_num = 0;
        Slab *valid_slabs[ec::ec_m];
        Slab *hole_slabs[ec::ec_m];
        if (rpc_compact) {
            int hole_id = 0;
            int hole_num = 0;
            for (int i = 0; i < ec::ec_k; i++) {
                if (!(holes[main_stripe] & (1 << i))) {
                    hole_num ++;
                }
            }
            Slab *parity_slabs[ec::ec_p];
            for (int i = 0; i < ec::ec_p; i++) {
                parity_slabs[i] = stripes[main_stripe]->get_slab(i + ec::ec_k);
                DEBUG_ASSERT(parity_slabs[i] != nullptr, "Parity slab should not be null");
            }
            for (int i = 0; i < ec::ec_k; i++) {
                auto main_slab = stripes[main_stripe]->get_slab(i);
                auto other_slab = stripes[1 - main_stripe]->get_slab(i);
                DEBUG_ASSERT(main_slab != nullptr && other_slab != nullptr, "Main slab and other slab should not be null");
                if (holes[main_stripe] & (1 << i)) {
                    valid_slabs[i] = main_slab; // This slab is not hole in main stripe, use it directly
                    hole_slabs[i] = other_slab;
                } else {
                    hole_slabs[i] = main_slab;
                    valid_slabs[i] = other_slab;
                    calc_delta_remote_rpc(valid_slabs[i], hole_slabs[i], parity_slabs, ec::ec_p, hole_id, hole_num);
                    network_used += main_slab->get_num_pages() * mm::page_size_ * ec::ec_p;
                    hole_id ++;
                    delta_num++;
                }
            }
            for (int i = 0; i < ec::ec_p; i++) {
                valid_slabs[i + ec::ec_k] = stripes[main_stripe]->get_slab(i + ec::ec_k);
                hole_slabs[i + ec::ec_k] = stripes[1 - main_stripe]->get_slab(i + ec::ec_k);
            }
        } else {
            Slab *delta_buffer[ec::ec_k]; // Buffer slabs for delta data
            int delta_idx[ec::ec_k]; // Buffer slabs for delta data
            for (int i = 0; i < ec::ec_k; i++) {
                delta_buffer[i] = nullptr;
            }
            for (int i = 0; i < ec::ec_k; i++) {
                auto main_slab = stripes[main_stripe]->get_slab(i);
                auto other_slab = stripes[1 - main_stripe]->get_slab(i);
                DEBUG_ASSERT(main_slab != nullptr && other_slab != nullptr, "Main slab and other slab should not be null");
                if (holes[main_stripe] & (1 << i)) {
                    valid_slabs[i] = main_slab; // This slab is not hole in main stripe, use it directly
                    hole_slabs[i] = other_slab;
                } else {
                    hole_slabs[i] = main_slab;
                    valid_slabs[i] = other_slab;
                    // Calculate delta data between main slab and other slab
                    DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
                    delta_buffer[delta_num] = buffer_slabs.front(); // Get a buffer slab for delta data
                    delta_idx[delta_num] = i; // Store the index of the delta slab
                    buffer_slabs.pop();
                    buffer_num--;
                    calc_delta_local(other_slab, main_slab, delta_buffer[delta_num]->get_start_addr());
                    delta_num++;
                }
            }
            DEBUG_ASSERT(delta_num <= ec::ec_k / 2, "Delta number should be less than ec::ec_k / 2");
            for (int i = 0; i < ec::ec_p; i++) {
                valid_slabs[i + ec::ec_k] = stripes[main_stripe]->get_slab(i + ec::ec_k);
                hole_slabs[i + ec::ec_k] = stripes[1 - main_stripe]->get_slab(i + ec::ec_k);
            }

            // Step 3: Calculate new parity and update parity slabs
            // Read two parity slabs to local
            Slab *parity_slabs[ec::ec_p];
            Slab *parity_local_buffer[ec::ec_p];
            for (int i = 0; i < ec::ec_p; i++) {
                parity_slabs[i] = valid_slabs[i + ec::ec_k]; // Use valid slabs as parity slabs
                DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
                parity_local_buffer[i] = buffer_slabs.front(); // Get a buffer slab for parity data
                buffer_slabs.pop();
                buffer_num--;
            }
            rma_parity(parity_slabs, parity_local_buffer, ec::ec_p, 0); // Read parity slabs to local buffer
            int block_size = valid_slabs[0]->get_num_pages() * mm::page_size_;
            unsigned char *tmp = static_cast<unsigned char *>(malloc(block_size));
            for (int i = 0; i < delta_num; i++) {
                // For every delta, update parity slabs
                unsigned char coef = ec::encode_matrix[i * ec::ec_k + delta_idx[i]];
                unsigned char *tbl_ij = ec::g_tbls + (i * ec::ec_k + delta_idx[i]) * 32;
                // tmp = coef * delta
                gf_vect_mul(block_size, tbl_ij, delta_buffer[i]->get_start_addr(), tmp);
                // Parity = parity ^ tmp
                for (int j = 0; j < ec::ec_p; j++) {
                    unsigned char *parity_data = static_cast<unsigned char *>(parity_local_buffer[j]->get_start_addr());
                    for (int k = 0; k < block_size; k++) {
                        parity_data[k] ^= tmp[k];
                    }
                }
                buffer_slabs.push(delta_buffer[i]); // Push the delta buffer slab back to the queue
                buffer_num++;
            }
            free(tmp);
            // Write the updated parity data back to remote slabs
            rma_parity(parity_slabs, parity_local_buffer, ec::ec_p, 1); // Write parity slabs back to remote
            // Push the buffer slabs back to the queue
            for (int i = 0; i < ec::ec_p; i++) {
                buffer_slabs.push(parity_local_buffer[i]);
                buffer_num++;
            }
        }

        // Step 4: Update metadata in slab and stripe
        // Create a new stripe with updated slabs
        auto new_stripe = new ec::SlabStripe(ec::ec_m, valid_slabs); // Allocate new stripe
        for (int i = 0; i < ec::ec_m; i++) {
            valid_slabs[i]->set_stripe(reinterpret_cast<uint64_t *>(new_stripe));
        }
        // Recheck the holes in new stripe
        for (int i = 0; i < ec::ec_m; i++) {
            if (valid_slabs[i]->is_empty()) {
                if (i >= ec::ec_k) {
                    common::error("Valid slab %d is empty, but it is a parity slab", i);
                    DEBUG_PANIC("Valid slab should not be empty, but it is a parity slab");
                }
                // common::info("Valid slab %d is empty, corner case", i);
                new_stripe->set_stripe_holes(i);
            }
        }
        ec::slab_stripe_lists_cc_->add_new_stripe(size_class, new_stripe);

        // Step 5: Release old slabs and old stripes
        for (int i = 0; i < ec::ec_m; i++) {
            // Release the old slab
            remote_memory_compaction_amount += hole_slabs[i]->get_num_pages() * mm::page_size_;
            if (i < ec::ec_k) {
                // remote_slabs_manager->remove_slab(hole_slabs[i]);
            }
            remote_pageheaps_[hole_slabs[i]->get_node_id()]->release_slab(hole_slabs[i]);
            amount_ += size_map.class_to_pages(size_class) * mm::page_size_;
        }

        for (auto stripe : stripes) {
            // Release the old stripe directly
            delete stripe;
        }
        DEBUG_ASSERT(buffer_num == max_buffer_slabs_, "Buffer slabs should be full after compaction");
        DEBUG_ASSERT(buffer_slabs.size() == max_buffer_slabs_, "Buffer slabs should be full after compaction");
        if (amount_ > 512 * MiB) {
            common::info("Remote memory compaction amount: %lu bytes, size class %d", amount_, size_class);
            break;
        }
    }
    DEBUG_ASSERT(buffer_num == max_buffer_slabs_, "Buffer slabs should be full after compaction");
    DEBUG_ASSERT(buffer_slabs.size() == max_buffer_slabs_, "Buffer slabs should be full after compaction");
    ec::slab_stripe_lists_cc_->unlock_current_size_class(size_class);
    return amount_;
}

void send_rma_req(int read_or_write, Slab *local_slab, Slab *remote_slab, uint32_t len) {
    if (read_or_write != 0 && read_or_write != 1) {
        common::error("Invalid read_or_write value, should be 0 or 1");
        DEBUG_PANIC("Invalid read_or_write value, should be 0 or 1");
        return;
    }
    debug_rma_used += len;
    ibv_qp *qp = net::tl_net_res->rcs[remote_slab->get_node_id()]->get_qp();
    ibv_sge sge;
    memset(&sge, 0, sizeof(sge));
    sge.addr = (uint64_t)local_slab->get_start_addr();
    sge.length = len;
    sge.lkey = local_slab->lkey;

    ibv_send_wr wr;
    memset(&wr, 0, sizeof(wr));
    wr.sg_list = &sge;
    wr.num_sge = 1;
    if (read_or_write == 0) {
        wr.opcode = IBV_WR_RDMA_READ; // Read remote slab
    } else {
        wr.opcode = IBV_WR_RDMA_WRITE; // Write remote slab
    }
    wr.send_flags = IBV_SEND_SIGNALED;
    wr.wr.rdma.remote_addr = (uint64_t)remote_slab->get_start_addr();
    wr.wr.rdma.rkey = remote_slab->rkey;
    ibv_send_wr *bad_wr = nullptr;
    if (ibv_post_send(qp, &wr, &bad_wr)) {
        common::error("Failed to post send request for valid slab");
        DEBUG_PANIC("Failed to post send request for valid slab");
        return;
    }
}

void RemoteMemoryCompaction::merge_two_sc_stripe_copy_way(ec::SlabStripe *stripe1, ec::SlabStripe *stripe2) {
    // common::info("Start merging two stripes, stripe1: %lu, stripe2: %lu", stripe1->get_stripe_id(), stripe2->get_stripe_id());
    int main_stripe = 0;
    ec::SlabStripe *stripes[2] = {stripe1, stripe2};
    int stripe_available_slot_num[2] = {0, 0};
    int available_slot_num[2][ec::ec_k]; // Available slot number for each slab in each stripe
    auto cur_size_class = stripe1->get_slab(0)->get_size_class();
    auto slab_len = stripe1->get_slab(0)->get_num_pages() * mm::page_size_;
    uint64_t new_stripe_id;
    uint64_t old_stripe_id;
    for (int i = 0; i < ec::ec_k; i++) {
        auto slab1 = stripe1->get_slab(i);
        auto slab2 = stripe2->get_slab(i);
        DEBUG_ASSERT(slab1 != nullptr && slab2 != nullptr, "Slab should not be null");
        // Get available slot number
        auto frag1 = slab1->get_available_slot_num();
        auto frag2 = slab2->get_available_slot_num();
        stripe_available_slot_num[0] += frag1;
        stripe_available_slot_num[1] += frag2;
        available_slot_num[0][i] = frag1;
        available_slot_num[1][i] = frag2;
    }

    if (stripe_available_slot_num[0] < stripe_available_slot_num[1]) {
        main_stripe = 0;
        new_stripe_id = stripe1->get_stripe_id();
        old_stripe_id = stripe2->get_stripe_id();
    } else {
        main_stripe = 1;
        new_stripe_id = stripe2->get_stripe_id();
        old_stripe_id = stripe1->get_stripe_id();
    }

    // Step 1: Read main slabs and fragment slabs to local buffer
    // If empty slab, just skip it
    if (rpc_compact) {
        for (int i = 0; i < ec::ec_m; i ++) {
            MergeRPC rpc;
            memset(&rpc, 0, sizeof(rpc));
            rpc.object_size = size_map.class_to_size(cur_size_class);
            rpc.object_num_per_slab = size_map.get_object_num_per_slab(cur_size_class);
            rpc.main_start = (uint64_t)stripes[main_stripe]->get_slab(i)->get_start_addr();
            rpc.frag_start = (uint64_t)stripes[1 - main_stripe]->get_slab(i)->get_start_addr();
            for (int j = 0; j < rpc.object_num_per_slab; j ++) {
                if (stripes[main_stripe]->get_slab(i)->test_slot(j)) {
                    rpc.bitmap_main[j / 64] |= (1ULL << (j % 64));
                }
                if (stripes[1 - main_stripe]->get_slab(i)->test_slot(j)) {
                    rpc.bitmap_frag [j / 64] |= (1ULL << (j % 64));
                }
            }
            rpc.if_send_parity = false; // Self-coding can merge parity without cross node transfer
            send_merge_rpc(i, rpc);
        }
    }
    // We still need to read remote pointer, this can be done by wait for MN reply
    // But we directly read here
    int rma_count = 0;
    Slab *main_slab_buffer[ec::ec_k];
    Slab *frag_slab_buffer[ec::ec_k];
    Slab *parity_slab_buffer[ec::ec_p];
    int slot_num = mm::size_map.get_object_num_per_slab(cur_size_class);
    for (int i = 0; i < ec::ec_k; i++) {
        if (available_slot_num[1 - main_stripe][i] == slot_num) {
            // This slab is empty, skip it
            main_slab_buffer[i] = nullptr;
            frag_slab_buffer[i] = nullptr;
            continue;
        }
        DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
        main_slab_buffer[i] = buffer_slabs.front(); // Get a buffer slab for main slab
        buffer_slabs.pop();
        buffer_num--;
        frag_slab_buffer[i] = buffer_slabs.front(); // Get a buffer slab for main slab
        buffer_slabs.pop();
        buffer_num--;
        send_rma_req(0, main_slab_buffer[i], stripes[main_stripe]->get_slab(i), slab_len); // Read main slab to local buffer
        send_rma_req(0, frag_slab_buffer[i], stripes[1 - main_stripe]->get_slab(i), slab_len); // Read fragment slab to local buffer
        rma_count += 2; // Two slabs read
    }

    for (int i = 0; i < ec::ec_p; i ++) {
        DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
        parity_slab_buffer[i] = buffer_slabs.front(); // Get a buffer slab for parity slab
        buffer_slabs.pop();
        buffer_num--;
        if (!rpc_compact) {
            send_rma_req(0, parity_slab_buffer[i], stripes[main_stripe]->get_slab(i + ec::ec_k), slab_len); // Read parity slab to local buffer
            rma_count++; // One parity slab read
        }
    }

    // Step 2: Poll send cq for completion
    ibv_wc wcs[rma_count];
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < rma_count) {
        release_one_slab();
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, rma_count, wcs);
        if (poll_result < 0) {
            common::error("Failed to poll send cq");
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
            complete_num += 1;
        }
    }

    // Step 3: Merge fragment slabs into main slabs
    struct ObjectMoved {
        safe::RemotablePointer *rp;
        Slab *slab[ec::ec_m]; // Slab of the object in slab1
        int slot_id = -1; // Slot ID of the object in slab1
        // For debugging
        uint64_t old_stripe_id;
        uint64_t old_addr = 0;
        uint64_t write_addr = 0;
    };
    std::vector<ObjectMoved> objs; // Store the remote pointers for later use
    objs.clear();

    for (int i = 0; i < ec::ec_k; i++) {
        if (available_slot_num[1 - main_stripe][i] == slot_num) {
            // This slab is empty, skip it
            continue;
        }
        DEBUG_ASSERT(main_slab_buffer[i] != nullptr && frag_slab_buffer[i] != nullptr, "Main slab and fragment slab should not be null");
        int object_size_class = cur_size_class;
        int object_size = mm::size_map.class_to_size(object_size_class);
        Slab *cur_main_slab = stripes[main_stripe]->get_slab(i);
        Slab *cur_frag_slab = stripes[1 - main_stripe]->get_slab(i);
        // common::info("Merging slabs, main slab: %lu, fragment slab: %lu, slot num: %d",
                    // cur_main_slab->get_slab_id(), cur_frag_slab->get_slab_id(), slot_num);
        int idx_1 = 0, idx_2 = 0;
        while (idx_2 < slot_num) {
            if (idx_1 >= slot_num) {
                // If idx_1 exceeds slot_num, it means we have moved all objects from slab1
                // Move to next slot in slab2
                DEBUG_ASSERT(cur_frag_slab->test_slot(idx_2) == 0, "Slot should be empty in fragment slab");
                idx_2++;
                continue;
            }

            if (cur_main_slab->test_slot(idx_1)) {
                // This slot is occupied in slab1, move to next slot
                idx_1 ++;
            } else if (!cur_frag_slab->test_slot(idx_2)) {
                // This slot is empty in both slabs, move to next slot
                idx_2 ++;
            } else {
                // This slot is occupied in slab2, move the object to slab1
                auto obj_addr_1 = static_cast<char *>(main_slab_buffer[i]->get_start_addr()) + idx_1 * object_size;
                auto obj_addr_2 = static_cast<char *>(frag_slab_buffer[i]->get_start_addr()) + idx_2 * object_size;
                // Calculate xor
                // Record the object RemotablePointer
                auto remote_ptr = *reinterpret_cast<uint64_t*>(obj_addr_2);
                auto old_remote_ptr = *reinterpret_cast<uint64_t*>(obj_addr_1);
                if (remote_ptr == 0) {
                    // This object is empty, skip it
                    idx_2++;
                    continue;
                }
                DEBUG_ASSERT(idx_1 < slot_num, "Index out of bounds for main slab");
                if (i == 0) {
                    //debug
                    auto obj_remote_addr_1 = static_cast<char *>((stripes[main_stripe]->get_slab(i)->get_start_addr())) + idx_1 * object_size;
                    auto obj_remote_addr_2 = static_cast<char *>((stripes[1 - main_stripe]->get_slab(i)->get_start_addr())) + idx_2 * object_size;
                    auto slab_id_from_pointer = ((safe::RemotablePointer *)remote_ptr)->load_pointer();
                    slab_id_from_pointer = safe::RemotablePointer::get_slab_id(slab_id_from_pointer);
                    if (slab_id_from_pointer != cur_frag_slab->get_slab_id()) {
                        // common::info("[1]Old slab ID mismatch, expected: %lu, got: %lu", cur_frag_slab->get_slab_id(), slab_id_from_pointer);
                    }
                    ObjectMoved obj_moved;
                    obj_moved.rp = reinterpret_cast<safe::RemotablePointer *>(remote_ptr);
                    for (int j = 0; j < ec::ec_m; j++) {
                        obj_moved.slab[j] = stripes[main_stripe]->get_slab(j);
                    }
                    obj_moved.slot_id = idx_1; // Slot ID in main slab
                    obj_moved.old_stripe_id= old_stripe_id;
                    obj_moved.old_addr = (uint64_t)obj_remote_addr_2;
                    obj_moved.write_addr = (uint64_t)obj_remote_addr_1;
                    objs.push_back(obj_moved);
                }
                // Copy the object data from slab2 to slab1
                memcpy(obj_addr_1, obj_addr_2, object_size);
                uint64_t d_first_word = *(uint64_t *)obj_addr_1;
                DEBUG_ASSERT(d_first_word == remote_ptr, "First word should be a pointer");
                // common::info("%lx -> %lx, copy from %lx to %lx", old_remote_ptr, remote_ptr,obj_remote_addr_2, obj_remote_addr_1);
                idx_1++;
                idx_2++;
            }
        }
    }

    // Step 4: Write main slabs and parity back to remote
    rma_count = 0;
    for (int i = 0; i < ec::ec_k; i++) {
        if (main_slab_buffer[i] == nullptr || frag_slab_buffer[i] == nullptr) {
            continue; // Skip empty slabs
        }
        send_rma_req(1, main_slab_buffer[i], stripes[main_stripe]->get_slab(i), slab_len); // Write main slab back to remote
        rma_count++;
    }

    if (!rpc_compact) {
        for (int i = 0; i < ec::ec_p; i++) {
            send_rma_req(1, parity_slab_buffer[i], stripes[main_stripe]->get_slab(i + ec::ec_k), slab_len); // Write parity slab back to remote
            rma_count++;
        }
    }

    // Poll send cq for completion
    complete_num = 0;
    while (complete_num < rma_count) {
        release_one_slab();
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, rma_count, wcs);
        if (poll_result < 0) {
            common::error("Failed to poll send cq");
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
            complete_num += 1;
        }
    }

    // Release buffers
    for (int i = 0; i < ec::ec_k; i++) {
        if (main_slab_buffer[i] != nullptr) {
            buffer_slabs.push(main_slab_buffer[i]);
            buffer_num++;
        }
        if (frag_slab_buffer[i] != nullptr) {
            buffer_slabs.push(frag_slab_buffer[i]);
            buffer_num++;
        }
    }

    for (int i = 0; i < ec::ec_p; i++) {
        if (parity_slab_buffer[i] != nullptr) {
            buffer_slabs.push(parity_slab_buffer[i]);
            buffer_num++;
        }
    }
    // Step 5: Update Remotable Pointers
    for (auto &obj : objs) {
        // Mark slot before updating the pointer
        for (int i = 0; i < ec::ec_m; i++) {
            auto slab = obj.slab[i];
            DEBUG_ASSERT(slab != nullptr, "Slab should not be null");
            slab->mark_slot(obj.slot_id); // Mark the slot as used
        }

        auto rp = obj.rp;
        DEBUG_ASSERT(rp != nullptr, "RemotablePointer should not be null");
        auto content = rp->load_pointer();
        // Check if object still in old position by checking the slab id
        if (content & safe::RemotablePointer::present_mask) {
            // Set slot clear
            for (int i = 0; i < ec::ec_m; i++) {
                auto slab = obj.slab[i];
                DEBUG_ASSERT(slab != nullptr, "Slab should not be null");
                slab->clear_slot(obj.slot_id);
            }
            continue; // Skip if the pointer is already present
        }

        if (content & safe::RemotablePointer::access_mask) {
            // Wait this A bit set 0
            while (remote_memory_compaction_stop == 0) {
                content = rp->load_pointer();
                if (!(content & safe::RemotablePointer::access_mask)) {
                    break;
                }
            }
            // Set slot clear
            continue;
        }

        auto old_id__ = safe::RemotablePointer::get_stripe_id(content);
        if (old_id__ != obj.old_stripe_id) {
            // common::info("[2]Old slab ID mismatch, expected: %lu, got: %lu", obj.old_slab_id, old_slab_id);
            // common::info("pointer: %lx", content);
            // common::info("slot id %d", obj.slot_id);
            // DEBUG_PANIC("Old slab ID mismatch");
            // Set slot clear
            for (int i = 0; i < ec::ec_m; i++) {
                auto slab = obj.slab[i];
                DEBUG_ASSERT(slab != nullptr, "Slab should not be null");
                slab->clear_slot(obj.slot_id);
            }
            continue; // Skip if the slab ID does not match
        }
        // Cas the pointer to the new slab
        uint64_t new_content = 0;
        new_content = safe::RemotablePointer::set_stripe_id(new_content, new_stripe_id);
        new_content = safe::RemotablePointer::set_object_slot(new_content, obj.slot_id);
        auto res = rp->cas_pointer(content, new_content);
        if (!res) {
            // Set slot clear
            for (int i = 0; i < ec::ec_m; i++) {
                auto slab = obj.slab[i];
                DEBUG_ASSERT(slab != nullptr, "Slab should not be null");
                slab->clear_slot(obj.slot_id);
            }
            common::info("Pointer: %lx cas failed, %lx -> %lx", rp, content, new_content);
            continue;
        } else {
            // common::info("Pointer: %lx cas success, %lx -> %lx", rp, content, new_content);
        }
    }

    // Step 6: Release old slabs and old stripes
    for (int i = 0; i < ec::ec_m; i++) {
        auto slab = stripes[1 - main_stripe]->get_slab(i);
        DEBUG_ASSERT(slab != nullptr, "Slab should not be null");
        if (i < ec::ec_k) {
            // common::info("Release Slab: %lu", slab->get_slab_id());
        }
        // remote_pageheaps_[slab->get_node_id()]->release_slab(slab);
        add_release_slabs(slab->get_node_id(), slab);
    }
    // common::info("Delete stripe: %lu", stripes[1 - main_stripe]->get_stripe_id());
    // delete stripes[1 - main_stripe]; // Release the fragment stripe
    // Add main stripe to the slab stripe list
    ec::slab_stripe_lists_sc_->add_new_stripe(cur_size_class, stripes[main_stripe]);
}

void RemoteMemoryCompaction::merge_two_stripe_copy_way(ec::SlabStripe *stripe1, ec::SlabStripe *stripe2) {
    int main_stripe = 0;
    ec::SlabStripe *stripes[2] = {stripe1, stripe2};
    int stripe_available_slot_num[2] = {0, 0};
    int available_slot_num[2][ec::ec_k]; // Available slot number for each slab in each stripe
    auto cur_size_class = stripe1->get_slab(0)->get_size_class();
    auto slab_len = stripe1->get_slab(0)->get_num_pages() * mm::page_size_;
    for (int i = 0; i < ec::ec_k; i++) {
        auto slab1 = stripe1->get_slab(i);
        auto slab2 = stripe2->get_slab(i);
        DEBUG_ASSERT(slab1 != nullptr && slab2 != nullptr, "Slab should not be null");
        // Get available slot number
        auto frag1 = slab1->get_available_slot_num();
        auto frag2 = slab2->get_available_slot_num();
        stripe_available_slot_num[0] += frag1;
        stripe_available_slot_num[1] += frag2;
        available_slot_num[0][i] = frag1;
        available_slot_num[1][i] = frag2;
    }

    if (stripe_available_slot_num[0] < stripe_available_slot_num[1]) {
        main_stripe = 0;
    } else {
        main_stripe = 1;
    }

    // Step 1: Read main slabs and fragment slabs to local buffer
    // If empty slab, just skip it
    auto cur1 = std::chrono::system_clock::now();
    if (rpc_compact) {
        // Send merge task to k nodes
        for (int i = 0; i < ec::ec_k; i ++) {
            MergeRPC rpc;
            memset(&rpc, 0, sizeof(rpc));
            rpc.object_size = size_map.class_to_size(cur_size_class);
            rpc.object_num_per_slab = size_map.get_object_num_per_slab(cur_size_class);
            rpc.main_start = (uint64_t)stripes[main_stripe]->get_slab(i)->get_start_addr();
            rpc.frag_start = (uint64_t)stripes[1 - main_stripe]->get_slab(i)->get_start_addr();
            for (int j = 0; j < rpc.object_num_per_slab; j ++) {
                if (stripes[main_stripe]->get_slab(i)->test_slot(j)) {
                    rpc.bitmap_main[j / 64] |= (1ULL << (j % 64));
                }
                if (stripes[1 - main_stripe]->get_slab(i)->test_slot(j)) {
                    rpc.bitmap_frag [j / 64] |= (1ULL << (j % 64));
                }
            }
            rpc.if_send_parity = true;
            send_merge_rpc(i, rpc);
        }
    }
    // We still need to read remote pointer, this can be done by wait for MN reply
    // But we directly read here
    int rma_count = 0;
    Slab *main_slab_buffer[ec::ec_k];
    Slab *frag_slab_buffer[ec::ec_k];
    Slab *parity_slab_buffer[ec::ec_p];
    int slot_num = mm::size_map.get_object_num_per_slab(cur_size_class);
    for (int i = 0; i < ec::ec_k; i++) {
        if (available_slot_num[1 - main_stripe][i] == slot_num) {
            // This slab is empty, skip it
            main_slab_buffer[i] = nullptr;
            frag_slab_buffer[i] = nullptr;
            continue;
        }
        DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
        main_slab_buffer[i] = buffer_slabs.front(); // Get a buffer slab for main slab
        buffer_slabs.pop();
        buffer_num--;
        frag_slab_buffer[i] = buffer_slabs.front(); // Get a buffer slab for main slab
        buffer_slabs.pop();
        buffer_num--;
        send_rma_req(0, main_slab_buffer[i], stripes[main_stripe]->get_slab(i), slab_len); // Read main slab to local buffer
        send_rma_req(0, frag_slab_buffer[i], stripes[1 - main_stripe]->get_slab(i), slab_len); // Read fragment slab to local buffer
        rma_count += 2; // Two slabs read
    }

    for (int i = 0; i < ec::ec_p; i ++) {
        DEBUG_ASSERT(!buffer_slabs.empty(), "Buffer slabs should not be empty");
        parity_slab_buffer[i] = buffer_slabs.front(); // Get a buffer slab for parity slab
        buffer_slabs.pop();
        buffer_num--;
        if (!rpc_compact) {
            send_rma_req(0, parity_slab_buffer[i], stripes[main_stripe]->get_slab(i + ec::ec_k), slab_len); // Read parity slab to local buffer
            rma_count++; // One parity slab read
        }
    }

    // Step 2: Poll send cq for completion
    ibv_wc wcs[rma_count];
    int poll_result = 0;
    int complete_num = 0;
    while (complete_num < rma_count) {
        release_one_slab();
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, rma_count, wcs);
        if (poll_result < 0) {
            common::error("Failed to poll send cq");
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
            complete_num += 1;
        }
    }
    auto cur2 = std::chrono::system_clock::now();
    auto read_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(cur2 - cur1);
    merge_read += read_duration.count();

    // Step 3: Merge fragment slabs into main slabs
    struct ObjectMoved {
        safe::RemotablePointer *rp;
        Slab *slab; // Slab of the object in slab1
        int slot_id = -1; // Slot ID of the object in slab1
        // For debugging
        uint64_t old_slab_id = 0;
        uint64_t old_addr = 0;
        uint64_t write_addr = 0;
    };
    std::vector<ObjectMoved> objs; // Store the remote pointers for later use
    objs.clear();

    for (int i = 0; i < ec::ec_k; i++) {
        if (available_slot_num[1 - main_stripe][i] == slot_num) {
            // This slab is empty, skip it
            continue;
        }
        DEBUG_ASSERT(main_slab_buffer[i] != nullptr && frag_slab_buffer[i] != nullptr, "Main slab and fragment slab should not be null");
        int object_size_class = cur_size_class;
        int object_size = mm::size_map.class_to_size(object_size_class);
        network_used += available_slot_num[1 - main_stripe][i] * object_size * ec::ec_p;
        Slab *cur_main_slab = stripes[main_stripe]->get_slab(i);
        Slab *cur_frag_slab = stripes[1 - main_stripe]->get_slab(i);
        // common::info("Merging slabs, main slab: %lu, fragment slab: %lu, slot num: %d",
                    // cur_main_slab->get_slab_id(), cur_frag_slab->get_slab_id(), slot_num);
        int idx_1 = 0, idx_2 = 0;
        while (idx_2 < slot_num) {
            if (idx_1 >= slot_num) {
                // If idx_1 exceeds slot_num, it means we have moved all objects from slab1
                // Move to next slot in slab2
                DEBUG_ASSERT(cur_frag_slab->test_slot(idx_2) == 0, "Slot should be empty in fragment slab");
                idx_2++;
                continue;
            }

            if (cur_main_slab->test_slot(idx_1)) {
                // This slot is occupied in slab1, move to next slot
                idx_1 ++;
            } else if (!cur_frag_slab->test_slot(idx_2)) {
                // This slot is empty in both slabs, move to next slot
                idx_2 ++;
            } else {
                // This slot is occupied in slab2, move the object to slab1
                auto obj_addr_1 = static_cast<char *>(main_slab_buffer[i]->get_start_addr()) + idx_1 * object_size;
                auto obj_addr_2 = static_cast<char *>(frag_slab_buffer[i]->get_start_addr()) + idx_2 * object_size;
                // Record the object RemotablePointer
                auto remote_ptr = *reinterpret_cast<uint64_t*>(obj_addr_2);
                auto old_remote_ptr = *reinterpret_cast<uint64_t*>(obj_addr_1);
                if (remote_ptr == 0) {
                    // This object is empty, skip it
                    idx_2++;
                    continue;
                }
                DEBUG_ASSERT(idx_1 < slot_num, "Index out of bounds for main slab");
                //debug
                auto obj_remote_addr_1 = static_cast<char *>((stripes[main_stripe]->get_slab(i)->get_start_addr())) + idx_1 * object_size;
                auto obj_remote_addr_2 = static_cast<char *>((stripes[1 - main_stripe]->get_slab(i)->get_start_addr())) + idx_2 * object_size;
                auto slab_id_from_pointer = ((safe::RemotablePointer *)remote_ptr)->load_pointer();
                slab_id_from_pointer = safe::RemotablePointer::get_slab_id(slab_id_from_pointer);
                if (slab_id_from_pointer != cur_frag_slab->get_slab_id()) {
                    // common::info("[1]Old slab ID mismatch, expected: %lu, got: %lu", cur_frag_slab->get_slab_id(), slab_id_from_pointer);
                }
                objs.push_back({(safe::RemotablePointer *)remote_ptr, cur_main_slab, idx_1, cur_frag_slab->get_slab_id()});
                // Copy the object data from slab2 to slab1
                memcpy(obj_addr_1, obj_addr_2, object_size);
                uint64_t d_first_word = *(uint64_t *)obj_addr_1;
                DEBUG_ASSERT(d_first_word == remote_ptr, "First word should be a pointer");
                // common::info("%lx -> %lx, copy from %lx to %lx", old_remote_ptr, remote_ptr,obj_remote_addr_2, obj_remote_addr_1);
                idx_1++;
                idx_2++;
            }
        }
    }
    auto cur3 = std::chrono::system_clock::now();
    auto memcpy_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(cur3 - cur2);
    merge_cpy += memcpy_duration.count();

    // Step 4: Write main slabs and parity back to remote
    rma_count = 0;
    for (int i = 0; i < ec::ec_k; i++) {
        if (main_slab_buffer[i] == nullptr || frag_slab_buffer[i] == nullptr) {
            continue; // Skip empty slabs
        }
        send_rma_req(1, main_slab_buffer[i], stripes[main_stripe]->get_slab(i), slab_len); // Write main slab back to remote
        rma_count++;
    }

    if (!rpc_compact) {
        for (int i = 0; i < ec::ec_p; i++) {
            send_rma_req(1, parity_slab_buffer[i], stripes[main_stripe]->get_slab(i + ec::ec_k), slab_len); // Write parity slab back to remote
            rma_count++;
        }
    }

    // Poll send cq for completion
    complete_num = 0;
    while (complete_num < rma_count) {
        release_one_slab();
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, rma_count, wcs);
        if (poll_result < 0) {
            common::error("Failed to poll send cq");
            DEBUG_PANIC("Failed to poll send cq");
            return;
        }
        for (int i = 0; i < poll_result; i++) {
            if (wcs[i].status != IBV_WC_SUCCESS) {
                common::error("Failed to send memory request, wc status: %s", ibv_wc_status_str(wcs[i].status));
                exit(1);
            }
            complete_num += 1;
        }
    }
    auto cur4 = std::chrono::system_clock::now();
    auto write_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(cur4 - cur3);
    merge_write += write_duration.count();

    // Release buffers
    for (int i = 0; i < ec::ec_k; i++) {
        if (main_slab_buffer[i] != nullptr) {
            buffer_slabs.push(main_slab_buffer[i]);
            buffer_num++;
        }
        if (frag_slab_buffer[i] != nullptr) {
            buffer_slabs.push(frag_slab_buffer[i]);
            buffer_num++;
        }
    }

    for (int i = 0; i < ec::ec_p; i++) {
        if (parity_slab_buffer[i] != nullptr) {
            buffer_slabs.push(parity_slab_buffer[i]);
            buffer_num++;
        }
    }
    // Step 5: Update Remotable Pointers
    for (auto &obj : objs) {
        // Mark slot before updating the pointer
        auto slab = obj.slab;
        DEBUG_ASSERT(slab != nullptr, "Slab should not be null");
        slab->mark_slot(obj.slot_id); // Mark the slot as used

        auto rp = obj.rp;
        DEBUG_ASSERT(rp != nullptr, "RemotablePointer should not be null");
        auto content = rp->load_pointer();
        // Check if object still in old position by checking the slab id
        if (content & safe::RemotablePointer::present_mask) {
            // Set slot clear
            slab->clear_slot(obj.slot_id);
            continue; // Skip if the pointer is already present
        }

        if (content & safe::RemotablePointer::access_mask) {
            // Wait this A bit set 0
            while (true) {
                content = rp->load_pointer();
                if (!(content & safe::RemotablePointer::access_mask)) {
                    break;
                }
            }
            // Set slot clear
            continue;
        }

        auto old_slab_id = safe::RemotablePointer::get_slab_id(content);
        if (old_slab_id != obj.old_slab_id) {
            // common::info("[2]Old slab ID mismatch, expected: %lu, got: %lu", obj.old_slab_id, old_slab_id);
            // common::info("pointer: %lx", content);
            // common::info("slot id %d", obj.slot_id);
            // DEBUG_PANIC("Old slab ID mismatch");
            // Set slot clear
            slab->clear_slot(obj.slot_id);
            continue; // Skip if the slab ID does not match
        }
        // Cas the pointer to the new slab
        uint64_t new_content = 0;
        auto cur_slab_id = slab->get_slab_id();
        DEBUG_ASSERT(cur_slab_id, "Slab ID should not be zero");
        new_content = safe::RemotablePointer::set_slab_id(new_content, cur_slab_id);
        new_content = safe::RemotablePointer::set_object_slot(new_content, obj.slot_id);
        auto res = rp->cas_pointer(content, new_content);
        if (!res) {
            // Set slot clear
            slab->clear_slot(obj.slot_id);
            common::info("Pointer: %lx cas failed, %lx -> %lx", rp, content, new_content);
            continue;
        } else {
            // common::info("%lu -> %lu", old_slab_id, cur_slab_id);
            // common::info("Set new pointer: %lx, old p: %lx, slab id: %lu, slot id: %d, remote_new_addr: %lx, remote_old_addr: %lx",
            //              new_content, content, cur_slab_id, obj.slot_id, obj.write_addr, obj.old_addr);
        }
    }
    auto cur5 = std::chrono::system_clock::now();
    auto metadata_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(cur5 - cur4);
    merge_update += metadata_duration.count();

    // Step 6: Release old slabs and old stripes
    for (int i = 0; i < ec::ec_m; i++) {
        auto slab = stripes[1 - main_stripe]->get_slab(i);
        DEBUG_ASSERT(slab != nullptr, "Slab should not be null");
        if (i < ec::ec_k) {
            // common::info("Release Slab: %lu", slab->get_slab_id());
        }
        // remote_pageheaps_[slab->get_node_id()]->release_slab(slab);
        add_release_slabs(slab->get_node_id(), slab);
    }
    auto cur6 = std::chrono::system_clock::now();
    auto release_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(cur6 - cur5);
    merge_release += release_duration.count();
    // delete stripes[1 - main_stripe]; // Release the fragment stripe
    // Add main stripe to the slab stripe list
    ec::slab_stripe_lists_cc_->add_new_stripe(cur_size_class, stripes[main_stripe]);
    auto cur7 = std::chrono::system_clock::now();
    auto add_new_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(cur7 - cur6);
    merge_add += add_new_duration.count();

}

uint64_t RemoteMemoryCompaction::remote_memory_compact_and_defrag(int size_class) {
    int coding_method_ = coding_method_rm(size_class); // 0 for self-coding, 1 for cross-coding
    int split_size_class = mm::size_map.get_size_class(mm::size_map.class_to_size(size_class) / ec::ec_k);
    // Step 0: Lock using size_class stripe list, switch to stand-by stripe list
    auto start_lock = std::chrono::system_clock::now();
    if (coding_method_ == 0) {
        if (!ec::slab_stripe_lists_sc_->lock_current_size_class(split_size_class)) {
            DEBUG_PANIC("");
            return 0; // Return 0 if failed to lock
        }
    } else {
        if(!ec::slab_stripe_lists_cc_->lock_current_size_class(size_class)) {
            DEBUG_PANIC("");
            return 0; // Return 0 if failed to lock
        }
    }
    auto end_lock = std::chrono::system_clock::now();
    auto lock_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_lock - start_lock);
    debug_lock_time += lock_duration.count();

    // Batch remove all empty stripes in the current size class
    uint64_t amount_ = 0;
    std::vector<ec::SlabStripe *> empty_stripes;
    int empty_stripe_num = 1001;
    if (default_release) {
        while (empty_stripe_num > 1000 && !remote_memory_compaction_stop) {
            empty_stripes.clear();
            if (coding_method_ == 0) {
                ec::slab_stripe_lists_sc_->batch_remove_empty_stripes(split_size_class, empty_stripes);
            } else {
                ec::slab_stripe_lists_cc_->batch_remove_empty_stripes(size_class, empty_stripes);
            }
            empty_stripe_num = empty_stripes.size();
            for (auto stripe : empty_stripes) {
                if (remote_memory_compaction_stop) {
                    return amount_;
                }
                DEBUG_ASSERT(stripe != nullptr, "Stripe should not be null");
                // common::info("Release empty stripe 1: %lu", stripe->get_stripe_id());
                release_stripe_directly(stripe);
                if (coding_method_ == 0) {
                    amount_ += mm::size_map.class_to_pages(split_size_class) * mm::page_size_ * ec::ec_m;
                    // debug_remote_memory_gc += mm::size_map.class_to_pages(split_size_class) * ec::ec_m;
                    debug_remote_memory_gc += 1;
                } else {
                    amount_ += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
                }
            }
        }
        return amount_;
    }
    std::vector<ec::FIND_MERGE_ABLE_STRIPE_RESULT_INFO> mergeable_stripes;
    int max_batch_num = 1024;
    auto start_loop = std::chrono::system_clock::now();
    while (!remote_memory_compaction_stop) {
        // break;
        auto start_find = std::chrono::system_clock::now();
        mergeable_stripes.clear();
        int find_num = 0;
        if (coding_method_ == 0) {
            // break;
            find_num = ec::slab_stripe_lists_sc_->batch_find_merge_able_stripes(split_size_class, max_batch_num, mergeable_stripes);
        } else {
            find_num = ec::slab_stripe_lists_cc_->batch_find_merge_able_stripes(size_class, max_batch_num, mergeable_stripes);
        }
        if (find_num != -1 && size_class == 32) {
            // common::info("Size Class: %d Find %d", size_class, find_num);
        }
        auto end_find = std::chrono::system_clock::now();
        auto find_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_find - start_find);
        debug_find_mergable_time.fetch_add(find_duration.count());
        for (auto stripe_info : mergeable_stripes) {
            if (remote_memory_compaction_stop) {
                return amount_;
            }
            if (stripe_info.result == ec::FIND_EMPTY_STRIPE) {
                // Release the empty stripe directly
                if (stripe_info.stripe1 != nullptr) {
                    auto start_release = std::chrono::system_clock::now();
                    // common::info("Release empty stripe 2: %lu", stripe_info.stripe1->get_stripe_id());
                    release_stripe_directly(stripe_info.stripe1);
                    if (coding_method_ == 0) {
                        amount_ += mm::size_map.class_to_pages(split_size_class) * mm::page_size_ * ec::ec_m;
                        remote_memory_compaction_amount += mm::size_map.class_to_pages(split_size_class) * mm::page_size_ * ec::ec_m;
                    } else {
                        amount_ += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
                        remote_memory_compaction_amount += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
                    }
                    auto end_release = std::chrono::system_clock::now();
                    auto release_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_release - start_release);
                    debug_release += release_duration.count();
                }
                if (stripe_info.stripe2 != nullptr) {
                    // common::info("Release empty stripe 3: %lu", stripe_info.stripe2->get_stripe_id());
                    auto start_release = std::chrono::system_clock::now();
                    release_stripe_directly(stripe_info.stripe2);
                    if (coding_method_ == 0) {
                        amount_ += mm::size_map.class_to_pages(split_size_class) * mm::page_size_ * ec::ec_m;
                        remote_memory_compaction_amount += mm::size_map.class_to_pages(split_size_class) * mm::page_size_ * ec::ec_m;
                    } else {
                        amount_ += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
                        remote_memory_compaction_amount += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
                    }
                    auto end_release = std::chrono::system_clock::now();
                    auto release_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_release - start_release);
                    debug_release += release_duration.count();
                }
                // continue;
            } else if (stripe_info.result == ec::FIND_MESHABLE_STRIPE_SUCCESS) {
                auto start_release = std::chrono::system_clock::now();
                // Merge Two stripes with copy-mechanism
                DEBUG_ASSERT(stripe_info.stripe1 != nullptr && stripe_info.stripe2 != nullptr, "Null stripe found");
                if (coding_method_ == 0) {
                    merge_two_sc_stripe_copy_way(stripe_info.stripe1, stripe_info.stripe2);
                } else {
                    merge_two_stripe_copy_way(stripe_info.stripe1, stripe_info.stripe2);
                }
                if (coding_method_ == 0) {
                    amount_ += mm::size_map.class_to_pages(split_size_class) * mm::page_size_ * ec::ec_m;
                    remote_memory_compaction_amount += mm::size_map.class_to_pages(split_size_class) * mm::page_size_ * ec::ec_m;
                } else {
                    amount_ += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
                    remote_memory_compaction_amount += mm::size_map.class_to_pages(size_class) * mm::page_size_ * ec::ec_m;
                }
                auto end_release = std::chrono::system_clock::now();
                auto release_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_release - start_release);
                debug_merge_defrag += release_duration.count();
            } else {
                common::error("Find mergeable stripes failed, result: %d", stripe_info.result);
            }
        }
        auto end_merge = std::chrono::system_clock::now();
        auto merge_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_merge - end_find);
        debug_merge_time += merge_duration.count();
        if (find_num < 3) {
            // No more mergeable stripes, break the loop
            break;
        }

        if (amount_ > 1024 * MiB) {
            // common::info("Remote memory compaction amount: %lu bytes, size class %d", amount_, size_class);
            break;
        }
    }
    auto end_loop = std::chrono::system_clock::now();
    auto loop_duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end_loop - start_loop);
    debug_loop += loop_duration.count();

    if (coding_method_ == 0) {
        ec::slab_stripe_lists_sc_->unlock_current_size_class(split_size_class);
    } else {
        ec::slab_stripe_lists_cc_->unlock_current_size_class(size_class);
    }
    return amount_;
}
} // namespace mm
