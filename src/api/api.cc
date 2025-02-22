#include "api/api.hh"
#include "pointer/pointer.hh"

namespace safe {


void safe_init() {
    reverse_pointer_map_init();
}

} // namespace safe
