/*
    Remote Slabs Management (remote_slabs.hh)
*/
#ifndef SWAP_REMOTE_SLABS_HH
#define SWAP_REMOTE_SLABS_HH

#include "common/macros.hh"
#include "mm/slab.hh"
#include <memory>
#include <vector>

namespace mm {

// Virtual class for SlabsList
enum FindSlabStatus {
    FOUND,
    NOT_FOUND,
};
struct FindSlabResult {
    FindSlabStatus status = NOT_FOUND; // Status of the slab finding operation
    int find_slabs_num = 0; // Number of slabs found
    // Array of found slabs, nullptr if not found
    // Managed by unique_ptr for automatic memory management
    std::unique_ptr<std::vector<Slab*>> slabs_array_pointer = nullptr;
};

// Use A Intrusive Linked List to manage slabs
class SlabIntrusiveListGeneric {
public:
    SlabIntrusiveListGeneric() = delete;
    SlabIntrusiveListGeneric(int size_class, int remote_node_id);
    virtual ~SlabIntrusiveListGeneric() = default;
    DISALLOW_COPY_AND_MOVE(SlabIntrusiveListGeneric);

    virtual void push_back_slab(Slab *slab) = 0;
    virtual FindSlabResult find_victims() = 0;
    virtual void remove_slab(Slab *slab) = 0;
protected:
    int size_class_;
    int remote_node_id_;
};

class SlabIntrusiveLists {
public:
    SlabIntrusiveLists() = delete;
    SlabIntrusiveLists(int remote_node_num, int size_class_num);
    ~SlabIntrusiveLists() = default;
    DISALLOW_COPY_AND_MOVE(SlabIntrusiveLists);

    void insert_slab(Slab *slab) {
        auto node_id = slab->get_node_id();
        auto size_class = slab->get_size_class();
        r_slabs_lists_[node_id][size_class]->push_back_slab(slab);
    }
    FindSlabResult find_victims(int size_class, int remote_node_id);
    void remove_slab(Slab *slab);

private:
    int remote_node_num_;
    int size_class_num_;
    // remote_node_id -> size_class -> SlabIntrusiveListGeneric*
    std::vector<std::vector<SlabIntrusiveListGeneric*>> r_slabs_lists_;
};

class SlabIntrusiveListLock : public SlabIntrusiveListGeneric {
public:
    SlabIntrusiveListLock(int size_class, int remote_node_id);
    ~SlabIntrusiveListLock() = default;
    DISALLOW_COPY_AND_MOVE(SlabIntrusiveListLock);

    void push_back_slab(Slab *slab) override;
    FindSlabResult find_victims() override;
    void remove_slab(Slab *slab) override;

private:
    void remove_slab_nolock(Slab *slab);
    // Use a spinlock to protect the list
    pthread_spinlock_t lock_;

    // Fixed List head and tail
    SlabIntrusiveListNode head_;
    SlabIntrusiveListNode tail_;
};

extern std::unique_ptr<SlabIntrusiveLists> remote_slabs_manager;
}

#endif // SWAP_REMOTE_SLABS_HH