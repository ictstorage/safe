/*
Remote Memory Compaction (rm_cmpc.hh)
*/
#ifndef MM_RM_CMP_HH
#define MM_RM_CMP_HH

#include "common/bitmap.hh"
#include "mm/pageheap.hh"
#include "mm/slab.hh"
#include "swap/ec_stripe.hh"
#include <cstdint>
#include <queue>
#include <sys/types.h>
#include <vector>
namespace mm {
// Function to get the amount of remote memory compaction
uint64_t get_remote_memory_compaction_amount();
uint64_t debug_get_remote_memory_gc();
struct CalcDeltaContext;
extern std::atomic<uint64_t> cpu_time;
extern std::atomic<uint64_t> network_used;

struct MergeRPC {
    bool if_send_parity;
    int object_size;
    int object_num_per_slab;
    uint64_t main_start;
    uint64_t frag_start;
    uint64_t bitmap_main[16];
    uint64_t bitmap_frag[16];
    uint64_t buffers[2];
    uint64_t lkey[2];
    uint64_t buffer_on_parity[2];
    uint64_t rkey[2];
};

struct DoneMerge {
    std::vector<int> idxs;
    std::vector<uint64_t> pointers;
};

class RemoteMemoryCompaction {
public:
    // Reproduce Carbink's remote memory compaction
    RemoteMemoryCompaction(PageHeap **remote_pageheaps);
    ~RemoteMemoryCompaction();


    static void remote_memory_compaction_execute(PageHeap **remote_pageheaps, bool defrag = false);
    static void get_gc_overhead();
    static void terminate();
private:
    // Remote memory compaction for a specific size class
    // Returns the amount of holes compacted

    uint64_t get_mn_gc_overhead(int node_id);
    uint64_t remote_memory_compact(int size_class);
    void compact_two_stripes(int size_class);
    CalcDeltaContext calc_delta_remote_rpc(Slab *valid_slab, Slab *hole_slab, Slab **parity_slabs, int parity_num, int hole_id, int hole_num);
    void release_stripe_directly(ec::SlabStripe *stripe);
    void calc_delta_local(Slab *valid_slab, Slab *hole_slab, void *delata_buffer);
    // void slab_defrag_baseline(int size_class, int slab_num, std::unique_ptr<std::vector<Slab *>> &slabs);
    void merge_two_stripe_copy_way(ec::SlabStripe *stripe1, ec::SlabStripe *stripe2);
    void merge_two_sc_stripe_copy_way(ec::SlabStripe *stripe1, ec::SlabStripe *stripe2);
    uint64_t remote_memory_compact_and_defrag(int size_class);
    void send_merge_rpc(int node_id, MergeRPC merge_rpc);
    std::vector<PageHeap *> remote_pageheaps_;
    // Local buffer for XOR calculation and Parity  calculation
    std::queue<Slab *> buffer_slabs;
    int max_buffer_slabs_ = 10; // Maximum number of 256KiB slabs in the buffer
    // bool rpc_compact = false;
    bool rpc_compact = true;
    bool defrag_ = false;
    Slab *remote_buffer[ec::ec_m][ec::ec_p];
};

// Struct for RPC-based remote memory compaction
struct DeltaBufferOnParityNode {
    int node_id; // Node ID of parity node
    uint64_t addr = 0; // Address of the delta buffer on parity node
    uint64_t rkey = 0; // Remote key for the delta buffer on parity node
}__attribute__((packed));

struct DeltaBufferOnDataNode {
    int node_id; // Node ID of parity node
    uint64_t addr = 0; // Address of the delta buffer on parity node
    uint64_t lkey = 0; // Remote key for the delta buffer on parity node
}__attribute__((packed));

struct RemoteCompactInfo {
    union CompactInfo{
        struct {
            int node_id; // Node ID of the node to compact
            int slab_size;
            int hole_id;
            int hole_num;
            uint64_t valid_slab_addr;
            uint64_t hole_slab_addr;
            uint64_t parity_slab_addr_on_parity_node[ec::ec_p];
            DeltaBufferOnDataNode delta_buffer_on_data_node[ec::ec_p]; // Delta buffer on data node
            DeltaBufferOnParityNode delta_buffer_on_parity_node[ec::ec_p]; // Delta buffer on parity node
        } data_node_calc_delta_info;
        struct {
            int node_id;
            int slab_size;
            uint64_t parity_slab_addr;
            int hole_id;
            int hole_num;
            DeltaBufferOnParityNode delta_buffer_on_parity_node; // At most k holes
        } parity_node_old_parity_info;
    } compact_info;
}__attribute__((packed));

struct CalcDeltaContext {
    DeltaBufferOnDataNode remote_delta_buffer[ec::ec_p];
    DeltaBufferOnParityNode remote_parity_buffer[ec::ec_p];
};

void rm_cmpc_init(int border_size);

} // namespace mm
#endif // MM_RM_CMP_HH