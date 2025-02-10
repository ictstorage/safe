#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "mm/sizemap.hh"
#include <cstdint>

namespace safe {

RemotablePointer::RemotablePointer(void* object_addr, uint32_t size_class) {
    // Reserve 48 bit of address space for object address
    uint64_t _addr = reinterpret_cast<uint64_t>(object_addr) & address_mask;
    pointer_ = _addr | present_mask;

    DEBUG_ASSERT(~(pointer_ & access_mask), "Access bit should not be set");
    DEBUG_ASSERT(pointer_ & present_mask, "Present bit should be set");
    DEBUG_ASSERT(~(pointer_ & moving_mask), "Moving bit should not be set");
    DEBUG_ASSERT(~(pointer_ & evicting_mask), "Evicting bit should not be set");
    size_class_ = size_class;
}

RemotablePointer::~RemotablePointer() {
    // Do nothing
}

void* RemotablePointer::dereference() {
    auto c = 0;
    while (c < 100) {
        c++;
        // Load Pointer
        uint64_t _rp = pointer_.load();
        // Check if M or E bit is set
        if (_rp & moving_mask || _rp & evicting_mask) {
            // If not small object, wait the object to be moved
            if (size_class_ >= mm::size_map.get_size_class_num()) {
                continue;
            }
            // Allocate a new object in threadlocal cache and copy data to it
            // Set new pointer if success
            // Set new pointer if failed, continue
            // If no avaliable space in threadlocal cache, wait the object to be moved
            continue;
        }

        // Set A bit and H byte
        auto cur_hot_byte = get_hotness_byte();
        uint64_t h_byte = (cur_hot_byte + 1) & 0xFF;
        auto res = cas_pointer(_rp, _rp | access_mask | (h_byte << hotness_shift));
        if (res == _rp) {
            // Success
            return reinterpret_cast<void*>(_rp & address_mask);
        }
        // If failed, continue and try again
    }

    DEBUG_PANIC("Dereference failed 10 times");
}

void RemotablePointer::cancel_dereference() {
    // Clear A bit
    uint64_t _rp = pointer_.load();
    auto res = cas_pointer(_rp, _rp & ~access_mask);
    if (res != _rp) {
        DEBUG_PANIC("Cancel dereference failed");
    }

}


} // namespace safe