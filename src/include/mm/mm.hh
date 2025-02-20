#ifndef MM_HH
#define MM_HH

#include "mm/pageheap.hh"
#include "mm/thread_slab_cache.hh"

namespace mm {

extern PageHeap *l_pageheap;
extern thread_local ThreadSlabCache *l_thread_slab_cache;

} // namespace mm

#endif // MM_HH