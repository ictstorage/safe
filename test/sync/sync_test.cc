#include "api/pointer.hh"
#include "common/debug_info.hh"
#include "mm/object.hh"
#include "mm/sizemap.hh"
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <future>
#include <sys/types.h>
#include <unistd.h>

int filter_move_object(safe::RemotablePointer *r_p) {
    while (true) {
        uint64_t _rp = 0;
        do {
            uint64_t _rp = reinterpret_cast<uint64_t>(r_p->load_pointer());
            if (_rp & safe::RemotablePointer::moving_mask || _rp & safe::RemotablePointer::present_mask) {
                common::error("These bits should not be set, pointer %p", _rp);
                return -1;
            }
        } while (_rp & safe::RemotablePointer::access_mask);

        auto _rp_m = _rp | safe::RemotablePointer::moving_mask;
        // Use CAS to update the pointer
        if (r_p->cas_pointer(_rp, _rp_m) != _rp) {
            continue;
        }

        // Move object to new place
        void *new_space = new char[256];
        memcpy(new_space, reinterpret_cast<void*>(_rp & safe::RemotablePointer::address_mask), 256);
        auto _rp_new_addr = reinterpret_cast<uint64_t>(new_space) | (_rp & ~safe::RemotablePointer::address_mask);
        _rp_new_addr &= ~safe::RemotablePointer::moving_mask;
        auto _rp_after_moving = r_p->cas_pointer(_rp_m, _rp_new_addr);
        if (_rp_after_moving != _rp_m) {
            common::info("Accessing during movin, new pointer %p", _rp_after_moving);
        }
    }
}

int user_deref_object(safe::RemotablePointer *r_p) {
    uint32_t last_version = 0;
    srand(time(NULL));
    while (true) {
        void *object = r_p->dereference();
        if (object != nullptr) {
            auto rev_p = reinterpret_cast<mm::ObjectMeta *>(object);
            auto _p= rev_p->get_reverse_pointer();
            if (_p != reinterpret_cast<uint64_t>(r_p)) {
                common::error("ObjectMeta::get_reverse_pointer() wrong value, expect %p, got %p", reinterpret_cast<uint64_t>(r_p), _p);
                return -1;
            }

            auto version = reinterpret_cast<uint32_t *>(reinterpret_cast<uint64_t>(object) + sizeof(mm::ObjectMeta));
            if (*version != last_version) {
                common::error("Object version wrong, expect %d, got %d", last_version , version);
                return -1;
            }

            last_version = *version = *version + 1;
        } else {
            common::error("Object is nullptr");
            return -1;
        }
        r_p->cancel_dereference();

        usleep(rand() % 100);
    }
    return 0;
}

int main () {
    // Test 1: User thread dereference object while filtering
    {
        void *object = new char[256];
        auto size_class = mm::size_map.get_size_class(256);
        safe::RemotablePointer *r_p = new safe::RemotablePointer(object, size_class);

        // Start two threads, and get thread return value
        auto f_1 = std::async(std::launch::async, user_deref_object, r_p);
        auto f_2 = std::async(std::launch::async, filter_move_object, r_p);

        auto res_1 = f_1.get();
        auto res_2 = f_2.get();

        if (res_1 != 0 || res_2 != 0) {
            common::info("Test 1: User thread dereference object while filtering failed");
        }
    }

    // Test 2: User thread free object while filtering
    return 0;
}