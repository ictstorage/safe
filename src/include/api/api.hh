#ifndef SAFE_ALLOC_HH
#define SAFE_ALLOC_HH

#include "pointer/pointer.hh"

namespace safe {

RemotablePointer* salloc(size_t size);
void sfree(RemotablePointer* r_p);
void* sdereference(RemotablePointer* r_p);
void scancel_dereference(RemotablePointer* r_p);

} // namespace safe

#endif // SAFE_ALLOC_HH