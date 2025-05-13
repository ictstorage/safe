#ifndef SAFE_ALLOC_HH
#define SAFE_ALLOC_HH

#include "api/pointer.hh"
#include "mm/mm.hh"

namespace safe {

// Initialize safe runtime.
// Start background threads.
void safe_init(int argc, char **argv);

// Destroy safe runtime.
// Stop background threads.
void safe_exit();

// Get the capacity of memory pool.
size_t safe_get_capacity();

// Allocate an object, return the remotable pointer of it.
RemotablePointer* salloc(size_t size);

// Free this object.
void sfree(RemotablePointer* r_p);

// Dereference the object.
void* sdereference(RemotablePointer* r_p);

// Cancel the dereference.
void scancel_dereference(RemotablePointer* r_p);

// Call this funtion to register current thread as a mutator.
// Then the thread can call salloc, sfree, sdereference, scancel_dereference.
void safe_mutator_register(int runtime = 0);

// Call this function to unregister current thread as a mutator.
void safe_mutator_unregister();

void report_memory_statistics();

} // namespace safe

#endif // SAFE_ALLOC_HH