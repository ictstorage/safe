#include "mm/global_slab_cache.hh"
#include "mm/pageheap.hh"
#include "mm/sizemap.hh"
namespace mm {

const SizeMap size_map;
GlobalSlabCache global_slab_cache;
PageHeap *l_pageheap;

} // namespace mm