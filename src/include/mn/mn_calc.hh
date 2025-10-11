#ifndef __MN_CALC_HH__
#define __MN_CALC_HH__

#include "mm/rm_cmpc.hh"
#include <cstdint>
enum MNCalcTaskType {
    UpdateParity = 505,
    CalcDelta = 506,
    DeltaSended = 507,
    EmptyCalc
};

struct ParityInfo {
    int parity_node_id; // Node ID of the parity slab
    uint64_t parity_address; // Address of the parity slab
};

struct MNCalcTask {
    MNCalcTaskType type;
    mm::RemoteCompactInfo remote_compact_info; // Information for remote memory compaction
}__attribute__((packed));

struct MNCalcReply {
}__attribute__((packed));

void mn_calc_init();
void mn_merge(mm::MergeRPC merge_rpc);
void execute_mn_calc_task(const MNCalcTask &task);

#endif // __MN_CALC_HH__