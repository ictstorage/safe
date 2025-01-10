#ifndef MM_EVICTING_HH
#define MM_EVICTING_HH

#include "common/macros.hh"
namespace mm {

class Evicting {
public:
    Evicting();
    ~Evicting();
    DISALLOW_COPY_AND_MOVE(Evicting);

    // Execute evicting
    static void evicting_execute();

private:
    void evicting_one_size_class(int size_class);

};

} // namespace mm

#endif // MM_EVICTING_HH