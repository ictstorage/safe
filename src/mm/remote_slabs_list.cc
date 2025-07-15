#include "mm/remote_slabs_list.hh"
#include "common/debug_assert.hh"
#include "common/macros.hh"
#include "mm/slab.hh"
#include <new>
#include <pthread.h>
#include <vector>

namespace mm {

SlabIntrusiveListLock::SlabIntrusiveListLock(int size_class, int remote_node_id)
    : SlabIntrusiveListGeneric(size_class, remote_node_id) {
    // Initialize the lock for the slab list
    pthread_spin_init(&lock_, PTHREAD_PROCESS_PRIVATE);
    head_.next = &tail_;
    head_.prev = nullptr;
    tail_.next = nullptr;
    tail_.prev = &tail_;
    size_class_ = size_class;
    remote_node_id_ = remote_node_id;
}

void SlabIntrusiveListLock::push_back_slab(Slab *slab) {
    DEBUG_ASSERT(slab->get_stat() == SlabStatus::REMOTE, "Slab status should be REMOTE");
    pthread_spin_lock(&lock_);
    // Insert the slab at the end of the list
    slab->list_node.next = &tail_;
    slab->list_node.prev = tail_.prev;
    slab->list_node.prev->next = &slab->list_node;
    slab->list_node.next->prev = &slab->list_node;
    slab->list_node.slab = slab; // Set the slab pointer in the list node
    pthread_spin_unlock(&lock_);
}

// ** NOTE **: Record next or prev pointer of the slab before calling this function
void SlabIntrusiveListLock::remove_slab(Slab *slab) {
    DEBUG_ASSERT(slab->get_stat() == SlabStatus::REMOTE, "Slab status should be REMOTE");
    DEBUG_ASSERT(slab->list_node.prev != nullptr, "Slab list node prev should not be null");
    DEBUG_ASSERT(slab->list_node.next != nullptr, "Slab list node next should not be null");
    // Remove the slab from the list
    pthread_spin_lock(&lock_);
    remove_slab_nolock(slab);
    pthread_spin_unlock(&lock_);
}

void SlabIntrusiveListLock::remove_slab_nolock(Slab *slab) {
    DEBUG_ASSERT(slab->get_stat() == SlabStatus::REMOTE, "Slab status should be REMOTE");
    DEBUG_ASSERT(slab->list_node.prev != nullptr, "Slab list node prev should not be null");
    DEBUG_ASSERT(slab->list_node.next != nullptr, "Slab list node next should not be null");
    // Remove the slab from the list
    slab->list_node.prev->next = slab->list_node.next;
    slab->list_node.next->prev = slab->list_node.prev;
    slab->list_node.prev = nullptr; // Clear the prev pointer
    slab->list_node.next = nullptr; // Clear the next pointer
}

FindSlabResult SlabIntrusiveListLock::find_victims() {
    FindSlabResult result;
    result.find_slabs_num = 0;
    result.status = FindSlabStatus::NOT_FOUND;
    result.slabs_array_pointer = std::make_unique<std::vector<Slab*>>();
    pthread_spin_lock(&lock_);
    auto slot_num = size_map.get_object_num_per_slab(size_class_);
    // Iterate through the list and find slabs to evict
    for (SlabIntrusiveListNode *node = head_.next; node != &tail_;) {
        auto slab = node->slab;
        DEBUG_ASSERT(slab->get_stat() == SlabStatus::REMOTE, "Slab status should be REMOTE");
        // We assume no concurrently GC
        auto cur_available_slot_num = slab->get_available_slot_num();
        if (cur_available_slot_num > slot_num / 2 && cur_available_slot_num < slot_num) {
            // If the slab is less than half full
            result.slabs_array_pointer->push_back(slab);
            result.find_slabs_num ++;
            result.status = FindSlabStatus::FOUND;
            if (result.find_slabs_num == 256) {
                // Limit the number of slabs to find
                break;
            }
        }
        node = node->next; // Move to the next slab
    }
    pthread_spin_unlock(&lock_);
    return result;
}

} // namespace mm