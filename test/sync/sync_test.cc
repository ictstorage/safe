#include "pointer/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/mm.hh"
#include "mm/sizemap.hh"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <sys/types.h>
#include <thread>
#include <unistd.h>

void filter_move_object(safe::RemotablePointer *r_p, int *ret) {
    srand(time(NULL));
    while (true) {
        uint64_t _rp = 0;
        do {
            _rp = reinterpret_cast<uint64_t>(r_p->load_pointer());
            if (_rp & safe::RemotablePointer::moving_mask || _rp & safe::RemotablePointer::evicting_mask) {
                common::error("M and E bit should not be set, pointer %p", _rp);
                *ret = -1;
                return;
            }
        } while (_rp & safe::RemotablePointer::access_mask);

        DEBUG_ASSERT(_rp != 0, "Pointer should not be nullptr");

        auto _rp_m = _rp | safe::RemotablePointer::moving_mask;
        // Use CAS to update the pointer
        if (!r_p->cas_pointer(_rp, _rp_m)) {
            // common::info("Moving bit set failed");
            continue;
        }

        // Move object to new place
        void *new_space = new char[256];
        memcpy(new_space,
               reinterpret_cast<void *>(
                   (_rp & safe::RemotablePointer::address_mask) |
                   safe::RemotablePointer::address_prefix),
               256);
        usleep(rand() % 50);
        auto _rp_new_addr = reinterpret_cast<uint64_t>(new_space) | (_rp & ~safe::RemotablePointer::address_mask);
        _rp_new_addr &= ~safe::RemotablePointer::moving_mask;
        if (!r_p->cas_pointer(_rp_m, _rp_new_addr)) {
            // common::info("Accessing during moving, round %lu", r);
        }

        static int c = 0;
        if (c++ % 10000 == 0) {
            common::info("Object moved to new place 10000 times");
        }

        usleep(rand() % 100 + 300);
    }

    *ret = 0;
}

void user_deref_object(safe::RemotablePointer *r_p, int *ret) {
    DEBUG_ASSERT(mm::l_thread_slab_cache == nullptr, "Thread slab cache should be nullptr");
    srand(time(NULL));
    mm::l_thread_slab_cache = new mm::ThreadSlabCache(mm::size_map.get_size_class_num(), mm::l_pageheap);
    mm::l_thread_slab_cache->allocate_object(mm::size_map.get_size_class(256));
    uint32_t last_version = 0;
    while (true) {
        void *object = r_p->dereference();
        if (object != nullptr) {
            auto version = reinterpret_cast<uint64_t *>(object);
            if (*version != last_version) {
                common::error("Object version wrong, expect %d, got %d", last_version , version);
                *ret = -1;
                return;
            }

            if (*version % 10000 == 0) {
                common::info("Object version %lu", *version);
            }
            last_version = *version = *version + 1;
        } else {
            common::error("Object is nullptr");
            *ret = -1;
            return;
        }
        r_p->cancel_dereference();


        static int c = 0;
        if (c++ % 10000 == 0) {
            common::info("User reference 10000 times");
        }
        usleep(rand() % 100);
    }
    *ret = 0;
}

int main () {
    uint64_t max_pages_usage = 10 * GiB / mm::page_size_;
    uint32_t max_small_slab_pages = 128;
    uint32_t min_mmap_pages = 2 * MiB / mm::page_size_;


    mm::l_pageheap = new mm::PageHeap(max_pages_usage, max_small_slab_pages, min_mmap_pages);
    // Test 1: User thread dereference object while filtering
    {
        void *object = new char[256];
        auto size_class = mm::size_map.get_size_class(256);
        safe::RemotablePointer *r_p = new safe::RemotablePointer(object, size_class);

        // Start two threads, and get thread return value
        // return value pointer
        int ret_1 = 0;
        int ret_2 = 0;


        std::thread t1(user_deref_object, r_p, &ret_1);
        std::thread t2(filter_move_object, r_p, &ret_2);

        // wait
        t1.join();
        t2.join();

        if (ret_1 == 0 && ret_2 == 0) {
            common::info("Test 1: User thread dereference object while filtering PASSED");
        } else {
            common::error("Test 1: User thread dereference object while filtering FAILED");
        }

    }

    // Test 2: User thread free object while filtering

    return 0;
}