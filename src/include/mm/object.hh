#ifndef MM_OBJECT_META_HH
#define MM_OBJECT_META_HH

#include <cstdint>
namespace mm {

class ObjectMeta {
public:
    ObjectMeta() = default;
    ~ObjectMeta() = default;

    void doSomething();

private:
    uint64_t data_;
};

} // namespace mm

#endif // MM_OBJECT_META_HH