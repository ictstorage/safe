#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/sizemap.hh"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <pthread.h>
#include <sys/types.h>
#include "mm/mm.hh"

namespace safe {

uint64_t RemotablePointer::address_prefix = 0;
pthread_spinlock_t reverse_pointer_map_lock;
std::unordered_map<void*, RemotablePointer*> reverse_pointer_map;

void reverse_pointer_map_init() {
    if (pthread_spin_init(&reverse_pointer_map_lock, PTHREAD_PROCESS_PRIVATE) != 0) {
        DEBUG_PANIC("Failed to initialize reverse pointer map lock");
    }
    reverse_pointer_map.clear();
}

RemotablePointer::RemotablePointer(void* object_addr, uint32_t size_class) {
    // Reserve 48 bit of address space for object address
    if (address_prefix == 0) {
        address_prefix = reinterpret_cast<uint64_t>(object_addr) & ~address_mask;
    }
    DEBUG_ASSERT(address_prefix == (reinterpret_cast<uint64_t>(object_addr) & ~address_mask), "Address prefix inconsistent");
    uint64_t _addr = reinterpret_cast<uint64_t>(object_addr) & address_mask;
    // Set hotness byte to 0
    _addr = set_hotness_byte(_addr, 0);
    pointer_.store(_addr | present_mask);

    DEBUG_ASSERT(~(pointer_ & access_mask), "Access bit should not be set");
    DEBUG_ASSERT(pointer_ & present_mask, "Present bit should be set");
    DEBUG_ASSERT(~(pointer_ & moving_mask), "Moving bit should not be set");
    DEBUG_ASSERT(~(pointer_ & evicting_mask), "Evicting bit should not be set");
    DEBUG_ASSERT(get_hotness_byte(pointer_) == 0, "Hotness byte should be 0");
    size_class_ = size_class;

    pthread_spin_lock(&reverse_pointer_map_lock);
    reverse_pointer_map[object_addr] = this;
    pthread_spin_unlock(&reverse_pointer_map_lock);
}

RemotablePointer::~RemotablePointer() {
    free();
}

bool check_timeout(std::chrono::high_resolution_clock::time_point start, uint32_t timeout) {
    auto end = std::chrono::high_resolution_clock::now();
    // get elapsed time in us
    auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    if (elapsed_us.count() > timeout) {
        common::error("Dereference timeout %d us", elapsed_us.count());
        return true;
    }
    return false;
}

void* RemotablePointer::dereference(uint32_t object_allocation_timeout) {
    uint32_t local_dereference_timeout = 500; // 500 us
    // start time us
    auto start = std::chrono::high_resolution_clock::now();
    while (true) {
        // Load Pointer
        uint64_t _rp = pointer_.load();
        // Check if M or E bit is set
        if (_rp & moving_mask || _rp & evicting_mask) {
            // If not small object, wait the object to be moved
            if (size_class_ >= mm::size_map.get_size_class_num()) {
                if (check_timeout(start, local_dereference_timeout)) {
                    DEBUG_PANIC("Dereference timeout");
                    return nullptr;
                }
                continue;
            }
            // Allocate a new object in threadlocal cache and copy data to it
            auto new_obj = mm::l_thread_slab_cache->allocate_object_from_local(size_class_);
            if (new_obj == nullptr) {
                // If no avaliable space in threadlocal cache, wait the object to be moved
                if (check_timeout(start, local_dereference_timeout)) {
                    DEBUG_PANIC("Dereference timeout");
                    return nullptr;
                }
                continue;
            } else {
                DEBUG_ASSERT(address_prefix == (reinterpret_cast<uint64_t>(new_obj) & (~address_mask)), "Address prefix inconsistent");
                // Copy data to new object
                memcpy(new_obj, reinterpret_cast<void*>((_rp & address_mask) | address_prefix), mm::size_map.class_to_size(size_class_));
                // Set new pointer
                auto new_addr = reinterpret_cast<uint64_t>(new_obj) | (_rp & ~address_mask);
                auto cur_hot_byte = get_hotness_byte(_rp);
                uint64_t h_byte = 0;
                if (cur_hot_byte < 0xFF) {
                    h_byte = (cur_hot_byte + 1) & 0xFFULL;
                }
                // Set A and P bit, H byte
                auto new_pointer = new_addr | access_mask | present_mask;
                new_pointer = set_hotness_byte(new_pointer, h_byte);
                // Unset M and E bit
                new_pointer &= ~(moving_mask | evicting_mask);
                auto res = cas_pointer(_rp, new_pointer);
                if (!res) {
                    // If failed, continue and try again
                    mm::l_thread_slab_cache->deallocate_object(size_class_, new_obj);
                    common::info("snapshot failed");
                    if (check_timeout(start, local_dereference_timeout)) {
                        DEBUG_PANIC("Dereference timeout");
                        return nullptr;
                    }
                    continue;
                } else {
                    // Success
                    pthread_spin_lock(&reverse_pointer_map_lock);
                    reverse_pointer_map.erase(reinterpret_cast<void*>((_rp & address_mask) | address_prefix));
                    reverse_pointer_map[new_obj] = this;
                    pthread_spin_unlock(&reverse_pointer_map_lock);
                    return new_obj;
                }
            }
        }

        // Set A bit and H byte
        auto cur_hot_byte = get_hotness_byte(_rp);
        uint64_t h_byte = 0;
        if (cur_hot_byte < 0xFF) {
            h_byte = (cur_hot_byte + 1) & 0xFFULL;
        }
        auto _rp_a = _rp | access_mask;
        auto _rp_h = set_hotness_byte(_rp_a, h_byte);
        auto res = cas_pointer(_rp, _rp_h);
        if (res) {
            // Success
            // ========================== Dereference Time ===============================
            // auto cur_time = std::chrono::high_resolution_clock::now();
            // // get elapsed time in ns
            // auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(cur_time - start);
            // static uint64_t total_time = 0;
            // static uint64_t total_count = 0;
            // static uint64_t max = 0;
            // if (elapsed_ns.count() > max) {
            //     max = elapsed_ns.count();
            //     common::info("Max dereference time %d ns", max);
            // }
            // total_count++;
            // total_time += elapsed_ns.count();
            // if (total_count % 10000 == 0) {
            //     common::info("Average dereference time %d ns", total_time / total_count);
            // }
            // ========================== Dereference Time ===============================

            return reinterpret_cast<void*>((_rp & address_mask) | address_prefix);
        }
        // If failed, continue and try again
        if (check_timeout(start, local_dereference_timeout)) {
            DEBUG_PANIC("Dereference timeout");
            return nullptr;
        }
    }
}

void RemotablePointer::cancel_dereference() {
    // Clear A bit
    uint64_t _rp = pointer_.load();
    auto res = cas_pointer(_rp, _rp & ~access_mask);
    if (!res) {
        DEBUG_PANIC("Cancel dereference failed");
    }

}

void RemotablePointer::free() {
    auto start = std::chrono::high_resolution_clock::now();
    pthread_spin_lock(&reverse_pointer_map_lock);
    reverse_pointer_map.erase(reinterpret_cast<void*>((pointer_.load() & address_mask) | address_prefix));
    pthread_spin_unlock(&reverse_pointer_map_lock);

    while (true) {
        auto cur_time = std::chrono::high_resolution_clock::now();
        // get elapsed time in us
        auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(cur_time - start);
        if (elapsed_us.count() > 100) {
            DEBUG_PANIC("Free timeout");
            return;
        }
        uint64_t _rp = pointer_.load();
        // If M or E bit is set, wait
        if (_rp & moving_mask || _rp & evicting_mask) {
            continue;
        }

        DEBUG_ASSERT((_rp & access_mask) == 0, "Access bit should not be set");

        // Set P bit to 0 and address to FFFF...
        auto res = cas_pointer(_rp, address_mask);
        if (res) {
            // Success
            return;
        }
    }
}

} // namespace safe