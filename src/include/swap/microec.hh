#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace microec {
class MicroECCodingTask {
public:
   MicroECCodingTask(uint8_t** data, uint8_t** parity_buffer, int *nodes_id, uint8_t** remote_data_buffer, uint8_t** remote_parity_buffer, uint64_t *lkeys, uint64_t *remote_keys, uint32_t segment_len, uint32_t K, uint32_t P);
  ~MicroECCodingTask() {}
  MicroECCodingTask(const MicroECCodingTask &) = delete;
  MicroECCodingTask &operator=(const MicroECCodingTask &) = delete;

  // return Counter value atomically
  uint32_t get_counter();

  // Increase counter.
  void increase_counter();

  // If Task done or not.
  int is_done();
  int get_done_cnt();

  void swap_out();

  std::string to_string();

  uint64_t get_task_load() {return (uint64_t)segment_len * K;}

private:
  // Counter for synchronizing with evictor thread
  std::atomic<uint32_t> counter;
  volatile int done;
  volatile uint32_t done_cnt;

  // (K, P) for EC
  uint32_t K;
  uint32_t P;
  uint32_t M; // M = K + P

  /*
   * Allocating and freeing buffer is placed
   * outside of MicroECCodingTask.
   */

  // data buffer
  uint8_t **data_buffer;
  uint8_t **remote_data_buffer;

  // parity buffer
  uint8_t **parity_buffer;
  uint8_t **remote_parity_buffer;

  uint64_t *remote_keys;
  uint64_t *lkeys;

  // Per segment length.
  uint32_t segment_len;

  int *nodes_id;
};

}