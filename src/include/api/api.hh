#ifndef SAFE_ALLOC_HH
#define SAFE_ALLOC_HH

#include "pointer/pointer.hh"

namespace safe {

// Initialize safe runtime.
// Start background threads.
void safe_init();

RemotablePointer* salloc(size_t size);
void sfree(RemotablePointer* r_p);
void* sdereference(RemotablePointer* r_p);
void scancel_dereference(RemotablePointer* r_p);

// This function will start a thread with the given function and arguments.
// The thread will dereference the object and cancel the dereference.
template <typename Function, typename... Args>
void new_mutator(Function func, Args&&... args);

} // namespace safe

#endif // SAFE_ALLOC_HH