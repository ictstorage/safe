#include "swap/microec.hh"
#include "common/debug_info.hh"
#include "mm/page.hh"
#include <atomic>
#include <cstdint>
#include <isa-l/erasure_code.h>
#include <sstream>
#include "net/net_resource.hh"
#include "swap/ec_stripe.hh"
int cMicroECMinimumSubBlockSize = 4 * KiB;
thread_local int counter = 0;
void sync(int* onflight) {
    int on_f = *onflight;
    if (on_f == 0) {
        return;
    }
    ibv_wc wcs[on_f];
    do {
        int poll_result = 0;
        int complete_num = 0;
        memset(wcs, 0, sizeof(wcs));
        poll_result = ibv_poll_cq(net::tl_net_res->send_cq, on_f, wcs);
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
        on_f -= complete_num;
    } while (on_f > 0);
    *onflight = 0;
}
namespace microec {
MicroECCodingTask::MicroECCodingTask(uint8_t** data, uint8_t** parity_buffer, int *nodes_id, uint8_t** remote_data_buffer, uint8_t** remote_parity_buffer, uint64_t *lkeys, uint64_t *remote_keys, uint32_t segment_len, uint32_t K, uint32_t P)
: K(K), P(P), M(K + P), data_buffer(data), parity_buffer(parity_buffer), segment_len(segment_len), remote_data_buffer(remote_data_buffer), remote_parity_buffer(remote_parity_buffer), lkeys(lkeys), remote_keys(remote_keys){
    this->nodes_id = nodes_id;
}

uint32_t MicroECCodingTask::get_counter() {
  return counter.load(std::memory_order_relaxed);
}

void MicroECCodingTask::swap_out() {
    // For one data.
    // [########] 
    // [####] first round.
    //     [##] second round.
    //       [#] third round.
    //        [#] last round.

    auto rest = segment_len;
    auto subblock_size = segment_len;

    // Data pointer array for encoding.
    uint8_t *subblock_data[K], *subblock_parity[P];
    for (uint32_t i = 0; i < K; i ++) {
        subblock_data[i] = data_buffer[i];
    }

    for (uint32_t i = 0; i < P; i ++) {
        subblock_parity[i] = parity_buffer[i];
    }

  // Decrease subblock_size exponentially.
    int min_sb = cMicroECMinimumSubBlockSize;
    if (min_sb > rest) {
        min_sb = rest / 2;
    }

    int onflight = 0;
    for (int i = 0; i < K; i ++) {
        auto qp = net::tl_net_res->rcs[nodes_id[i]]->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        // common::info("%lu, %lu", (uintptr_t)data_buffer[i], lkeys[i]);
        sge.addr = (uintptr_t)data_buffer[i];
        sge.length = segment_len;
        sge.lkey = lkeys[i];

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        // common::info("remote addr: %lu, rkey: %lu", (uint64_t)remote_data_buffer[i], remote_keys[i]);
        wr.wr.rdma.remote_addr = (uint64_t)remote_data_buffer[i];
        wr.wr.rdma.rkey = remote_keys[i];
        wr.wr_id = counter++;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            common::error("Failed to post send request for valid slab");
            DEBUG_PANIC("Failed to post send request for valid slab");
            return;
        }
        onflight ++;
    }
  while (rest) {
    if ((rest / 2) >= min_sb) {
      subblock_size /= 2;
    } else if (rest >= min_sb) {
      subblock_size = min_sb;
    } else {
      subblock_size = rest;
    }
    rest -= subblock_size;

    ec_encode_data(subblock_size, K, P, ec::g_tbls, subblock_data, subblock_parity);

    // Sync
    sync(&onflight);
    // common::info("MicroEC encoding subblock size %u", subblock_size);

    for (int i = K; i < K + P; i ++) {
        auto qp = net::tl_net_res->rcs[nodes_id[i]]->get_qp();
        ibv_sge sge;
        memset(&sge, 0, sizeof(sge));
        sge.addr = (uintptr_t)subblock_parity[i - K];
        sge.length = subblock_size;
        sge.lkey = lkeys[i];

        ibv_send_wr wr;
        memset(&wr, 0, sizeof(wr));
        wr.sg_list = &sge;
        wr.num_sge = 1;
        wr.opcode = IBV_WR_RDMA_WRITE;
        wr.send_flags = IBV_SEND_SIGNALED;
        wr.wr.rdma.remote_addr = (uint64_t)remote_parity_buffer[i - K];
        wr.wr.rdma.rkey = remote_keys[i];
        wr.wr_id = 0;
        ibv_send_wr *bad_wr = nullptr;
        if (ibv_post_send(qp, &wr, &bad_wr)) {
            common::error("Failed to post send request for valid slab");
            DEBUG_PANIC("Failed to post send request for valid slab");
            return;
        }
        onflight ++;
    }
    // Update subblock pointer.
    for (uint32_t i = 0; i < K; i ++) {
      subblock_data[i] += subblock_size;
    }
    for (uint32_t i = 0; i < P; i ++) {
      subblock_parity[i] += subblock_size;
    }
  }
  sync(&onflight);
}

std::string MicroECCodingTask::to_string() {
  std::stringstream ss;
  ss << "\n    data buffer  : " << data_buffer << " len: " << segment_len;
  ss << "\n    pairty buffer: " << parity_buffer;
  return ss.str();
}

} // namespace microec