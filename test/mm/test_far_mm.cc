// Test Far Cache Logic in local mm
// Start 24 far_cache alloc threads, 18 release threads
// alloc_thread allocate object through far cache, assert this object not being used
// release_thread randomly release some objects, if slab empty, then release it.
#include "common/concurrent_map.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "common/normal_list.hh"
#include "mm/page.hh"
#include "mm/pageheap.hh"
#include "mm/far_cache.hh"
#include "mm/sizemap.hh"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <pthread.h>
#include <sys/types.h>
#include <thread>
#include <vector>

using namespace mm;

#define ALLOCER_NUM 15
#define RELEASER_NUM 27
#define LIST_NUM 24

PageHeap *ph;
std::atomic<int> alloc_count{0};
std::mutex print_mtx;
struct TestObj {
    RemoteObjectSlot slot;
    int no = -1; // key for alloc_map
};
common::ConcurrentMap<uint64_t, TestObj> alloc_map;
struct TestObjList {
    TestObjList() {
        pthread_spin_init(&lock, PTHREAD_PROCESS_PRIVATE);
    }
    ~TestObjList() {
        pthread_spin_destroy(&lock);
    }
    common::LinkedList<TestObj> remote_object_slots;
    pthread_spinlock_t lock;
};
std::vector<TestObjList> test_obj_lists(LIST_NUM);

void alloc_thread(int td_n) {
    auto far_cache = new FarCache(size_map.get_size_class_num(), ph);
    auto size_class = size_map.get_size_class(4 * KiB);
    while (true) {
        auto obj = far_cache->allocate_object_with_rkey(size_class);
        if (!obj.ptr) {
            common::error("Allocate from far cache failed");
            return;
        }
        auto obj_no = alloc_count.fetch_add(1);
        if (alloc_count % 1000000 == 0) {
            print_mtx.lock();
            common::info("Alloc count: %d", alloc_count.load());
            print_mtx.unlock();
        }
        uint64_t key = (uint64_t)obj.slab * 64 + obj.slot_idx;
        TestObj value;
        if (alloc_map.find(key, value)){
            print_mtx.lock();
            common::error("Object already allocated, no: %d, slab: %p, slot_idx: %u", value.no, value.slot.slab, value.slot.slot_idx);
            common::error("Current obj no: %d, slab: %p, slot_idx: %u", obj_no, obj.slab, obj.slot_idx);
            print_mtx.unlock();
            return;
        }
        // common::info("Alloc object no: [%d], slab: %p, slot_idx: %u", obj_no, obj.slab, obj.slot_idx);
        alloc_map.insert(key, {obj, obj_no});
        // Randomly choose a list to insert the object
        auto list_n = rand() % LIST_NUM;
        pthread_spin_lock(&test_obj_lists[list_n].lock);
        test_obj_lists[list_n].remote_object_slots.push_back({obj, obj_no});
        pthread_spin_unlock(&test_obj_lists[list_n].lock);
    }
}

void release_thread() {
    while (true) {
        // Randomly choose a list to release objects
        auto list_n = rand() % LIST_NUM;
        pthread_spin_lock(&test_obj_lists[list_n].lock);
        if (test_obj_lists[list_n].remote_object_slots.empty()) {
            pthread_spin_unlock(&test_obj_lists[list_n].lock);
            return;
        }
        auto obj = test_obj_lists[list_n].remote_object_slots.pop_front();
        pthread_spin_unlock(&test_obj_lists[list_n].lock);
        auto slab = obj.slot.slab;
        if (!slab) {
            common::error("Slab is null");
            return;
        }
        slab->clear_slot(obj.slot.slot_idx);
        if (slab->is_empty() && slab->get_stat() == SlabStatus::REMOTE) {
            // If slab is empty, release it
            uint64_t key_1 = (uint64_t)slab * 64 + 0;
            uint64_t key_2 = (uint64_t)slab * 64 + 1;
            TestObj value;
            auto res = alloc_map.obtain(key_1, value);
            // common::info("Releasing slab %p, no: [%d]", slab, value.no);
            if (res == common::ObtainRetCode::LOCKED) {
                common::error("Slab %p index %d is locked, should not happen", slab, 0);
                // DEBUG_PANIC("Object locked, should not happen");
            } else if (res == common::ObtainRetCode::NOT_FOUND) {
                DEBUG_PANIC("Object not found in alloc_map, should not happen");
            }
            // common::info("Slab %p released, no: [%d]", slab, value.no);

            res = alloc_map.obtain(key_2, value);
            // common::info("Releasing slab %p, no: [%d]", slab, value.no);
            if (res == common::ObtainRetCode::LOCKED) {
                common::error("Slab %p index %d is locked, should not happen", slab, 1);
                // DEBUG_PANIC("Object locked, should not happen");
            } else if (res == common::ObtainRetCode::NOT_FOUND) {
                DEBUG_PANIC("Object not found in alloc_map, should not happen");
            }
            ph->release_slab(slab);
            // common::info("Slab %p released, no: [%d]", slab, value.no);
        }
    }
}


int main() {
    int max_page_usage = 38 * GiB / mm::page_size_;
    int least_mmap_pages = 1 * GiB / mm::page_size_;
    ph = new PageHeap(max_page_usage, 128, least_mmap_pages, true);
    if (!ph){
        common::error("PageHeap initialization failed");
        return -1;
    }

    // Generate Object List for each thread
    for (int i = 0; i < ALLOCER_NUM; ++i) {
        std::thread(alloc_thread, i).detach();
    }

    for (int i = 0; i < RELEASER_NUM; ++i) {
        std::thread(release_thread).detach();
    }

    while (true) {}
}