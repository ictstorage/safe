#ifndef MM_OBJECT_META_HH
#define MM_OBJECT_META_HH

#include <cstdint>
namespace mm {

class ObjectMeta {
public:
    ObjectMeta() = default;
    ~ObjectMeta() = default;

    uint64_t get_reverse_pointer() const {
        return reverse_pointer;
    }

private:
    uint64_t reverse_pointer;
};

} // namespace mm

#endif // MM_OBJECT_META_HH