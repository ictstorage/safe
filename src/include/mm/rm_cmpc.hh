/*
Remote Memory Compaction (rm_cmpc.hh)
*/
#include "mm/pageheap.hh"
#include "swap/ec_stripe.hh"
#include <cstdint>
#include <vector>
namespace mm {
class RemoteMemoryCompaction {
public:
    // Reproduce Carbink's remote memory compaction
    RemoteMemoryCompaction(PageHeap **remote_pageheaps);
    ~RemoteMemoryCompaction();


    static void remote_memory_compaction_execute(PageHeap **remote_pageheaps);
    static void terminate();
private:
    // Remote memory compaction for a specific size class
    // Returns the amount of holes compacted
    uint64_t remote_memory_compact(int size_class);
    void compact_two_stripes(int size_class);
    void release_stripe_directly(ec::SlabStripe *stripe);
    std::vector<PageHeap *> remote_pageheaps_;
};
} // namespace mm