#include "mm/pageheap.hh"
#include "api/pointer.hh"
#include "common/debug_assert.hh"
#include "common/debug_info.hh"
#include "mm/mm.hh"
#include "mm/slab.hh"
#include "net/net_resource.hh"
#include <asm-generic/errno.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <infiniband/verbs.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <utility>

namespace mm {


#if (BREAKDOWN_RELEASE_SLAB)
    uint64_t batch_alloc_slab_failed_times;
    uint64_t batch_alloc_slab_success_times;
#endif

int check = 0;
void PageHeap::stat_check() {
    if (!check) {
        return;
    }
    int free_pages = 0;
    for (int i = 0; i < max_small_slab_pages_; i++) {
        free_pages += free_small_slab_nums[i];
    }
    free_pages += free_large_slab_num;
    if (free_pages != free_pages_) {
        common::error("Free pages not match: %ld, %d", free_pages_.load(), free_pages);
        DEBUG_PANIC("Free pages not match");
    }
    if (free_pages + used_pages_ != mmapped_pages_) {
        common::error("Total pages not match: %ld, %ld", free_pages + used_pages_, max_pages_usage_);
        DEBUG_PANIC("Total pages not match");
    }
}

Slab *PageHeap::allocate_slab(uint32_t num_pages) {
    pthread_spin_lock(&pageheap_lock);
    if (used_pages_ + num_pages > max_pages_usage_) {
        pthread_spin_unlock(&pageheap_lock);
        #if (BREAKDOWN_RELEASE_SLAB)
            if (node_id_ == -1 && safe::eval == 1) {
                batch_alloc_slab_failed_times ++;
            }
        #endif
        return nullptr;
    }
    stat_check();
    Slab *slab = nullptr;

    if (num_pages <= max_small_slab_pages_) {
        slab = find_free_small_slab(num_pages);
    }

    if (slab == nullptr) {
        slab = allocate_large_slab(num_pages);
        if (slab == nullptr) {
            stat_check();
            if (free_large_slab_num != 0) {
                common::error("Free large slab remains in pageheap %d, allocate page num %d failed", free_large_slab_num, num_pages);
                for (auto it = free_large_slab_set.begin(); it != free_large_slab_set.end(); it++) {
                    auto slab = *it;
                    common::error("Free large slab %p, page num %d", slab->get_start_addr(), slab->get_num_pages());
                }
                DEBUG_PANIC("Free large slab remains in pageheap");
            }
            stat_check();
            pthread_spin_unlock(&pageheap_lock);
            #if (BREAKDOWN_RELEASE_SLAB)
                if (node_id_ == -1 && safe::eval == 1) {
                    batch_alloc_slab_failed_times++;
                }
            #endif
            return nullptr;
        }
    }

    if (slab->get_num_pages() < num_pages) {
        common::error("Allocate large slab failed: requested %d pages, got %d pages", num_pages, slab->get_num_pages());
        DEBUG_PANIC("Allocate large slab failed");
    } else if (slab->get_num_pages() > num_pages) {
        split_slab(&slab, num_pages, &slab, 1);
    }

    free_pages_ -= num_pages;
    used_pages_ += num_pages;
    alloc_amou += num_pages;
    if (node_id_ == -1) {
        slab->set_stat(SlabStatus::THREAD_LOCAL);
    } else {
        slab->set_stat(SlabStatus::INVALID);
    }
    stat_check();
    pthread_spin_unlock(&pageheap_lock);
    #if (BREAKDOWN_RELEASE_SLAB)
        if (node_id_ == -1 && safe::eval == 1) {
            batch_alloc_slab_success_times++;
        }
    #endif
    return slab;
}

void PageHeap::batch_allocate_small_slabs(uint32_t slab_nums, uint32_t num_pages, uint32_t *got, Slab **slabs) {
    pthread_spin_lock(&pageheap_lock);
    #if (BREAKDOWN_RELEASE_SLAB)
        // std::chrono::time_point<std::chrono::high_resolution_clock> start;
        // if (node_id_ == -1 && safe::eval == 1) {
        //     start = std::chrono::high_resolution_clock::now();
        // }
    #endif
    if (used_pages_ + num_pages > max_pages_usage_) {
        pthread_spin_unlock(&pageheap_lock);
        #if (BREAKDOWN_RELEASE_SLAB)
            if (node_id_ == -1 && safe::eval == 1) {
                batch_alloc_slab_failed_times++;
            }
        #endif
        return;
    }

    stat_check();
    if (slab_nums * num_pages + used_pages_ > max_pages_usage_) {
        auto available_pages = max_pages_usage_ - used_pages_;
        slab_nums = available_pages / num_pages;
    }
    auto slab_got = 0;
    while (slab_got < slab_nums) {
        Slab *slab = find_free_small_slab(num_pages);
        if (slab == nullptr) {
            slab = allocate_large_slab(num_pages);
            if (slab == nullptr) {
                used_pages_ += slab_got * num_pages;
                free_pages_ -= slab_got * num_pages;
                alloc_amou += slab_got * num_pages;
                stat_check();
                #if (BREAKDOWN_RELEASE_SLAB)
                    if (node_id_ == -1 && safe::eval == 1) {
                        // auto end1 = std::chrono::high_resolution_clock::now();
                        // auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end1 - start);
                        if (slab_got == 0) {
                            batch_alloc_slab_failed_times++;
                            // batch_alloc_slab_failed += duration.count();
                        } else {
                            batch_alloc_slab_success_times++;
                            // batch_alloc_slab_success += duration.count();
                        }
                    }
                #endif
                pthread_spin_unlock(&pageheap_lock);
                return;
            }
        }

        if (slab->get_num_pages() < num_pages) {
            common::error("Allocate large slab failed: requested %d pages, got %d pages", num_pages, slab->get_num_pages());
            DEBUG_PANIC("Allocate large slab failed");
        } else if (slab->get_num_pages() > num_pages) {
            auto num_can_split = slab->get_num_pages() / num_pages;
            if (num_can_split > slab_nums - slab_got) {
                num_can_split = slab_nums - slab_got;
            }
            split_slab(&slab, num_pages, &slabs[slab_got], num_can_split);
            slab_got += num_can_split;
            *got = slab_got;
            for (uint32_t i = 0; i < num_can_split; i++) {
                slabs[slab_got - num_can_split + i]->set_stat(SlabStatus::THREAD_LOCAL);
                // debug_slab_map[slabs[slab_got - num_can_split + i]] = 1;
            }
        } else {
            slabs[slab_got] = slab;
            slab_got++;
            *got = slab_got;
            slab->set_stat(SlabStatus::THREAD_LOCAL);
            // debug_slab_map[slab] = 1;
        }
    }
    used_pages_ += slab_got * num_pages;
    free_pages_ -= slab_got * num_pages;
    alloc_amou += slab_got *num_pages;
    stat_check();
    pthread_spin_unlock(&pageheap_lock);
    #if (BREAKDOWN_RELEASE_SLAB)
        if (node_id_ == -1 && safe::eval == 1) {
            // auto end1 = std::chrono::high_resolution_clock::now();
            // auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(end1 - start);
            if (slab_got == 0) {
                batch_alloc_slab_failed_times++;
                // batch_alloc_slab_failed += duration.count();
            } else {
                batch_alloc_slab_success_times++;
                // batch_alloc_slab_success += duration.count();
            }
        }
    #endif
}

Slab *PageHeap::allocate_large_slab(uint32_t num_pages) {
    // Find a free large slab not smaller than num_pages.
    Slab lb(nullptr, num_pages, 0, 0, -1);
    auto it = free_large_slab_set.lower_bound(&lb);
    if (it != free_large_slab_set.end()) {
        Slab *slab = *it;
        free_large_slab_set.erase(it);
        free_large_slab_num -= slab->get_num_pages();
        return slab;
    }

    // If no available slab is found, request system.
    // If system hugepages used up, return nullptr.

    // Align to min_mmap_pages_
    auto aligned_num_pages = num_pages % least_mmap_pages_ == 0 ? num_pages : (num_pages / least_mmap_pages_+ 1) * least_mmap_pages_;

    // if (mmapped_pages_ + aligned_num_pages > max_pages_usage_) {
    //     return nullptr;
    // }

    auto memory_size = aligned_num_pages * mm::page_size_;
    void *hugepage_addr = nullptr;
    uint32_t l_key = 0, r_key = 0;
    if (node_id_ == -1) {
        hugepage_addr = mmap(nullptr, memory_size, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
        mmapped_area_->insert(std::make_pair(reinterpret_cast<uint64_t>(hugepage_addr), memory_size));
        // If mmap failed, return nullptr.
        if (hugepage_addr == MAP_FAILED) {
            common::trace("Failed to allocate hugepage with %d pages", aligned_num_pages);
            return nullptr;
        }

        if (!local_only) {
            // Register mr for the memory.
            auto mr = ibv_reg_mr(net::g_net_res->get_pd(), hugepage_addr, memory_size,
            IBV_ACCESS_LOCAL_WRITE | IBV_ACCESS_REMOTE_READ | IBV_ACCESS_REMOTE_WRITE);
            if (mr == nullptr) {
                common::error("Failed to register memory region");
                return nullptr;
            }
            mrs.push_back(mr);
            l_key = mr->lkey;
            r_key = mr->rkey;
        }
    } else {
        // Get current rc to node_id_.
        auto rc = net::tl_net_res->rcs[node_id_];
        // Send request to remote node.
        auto remote_slab_info = rc->req_mem(memory_size);
        if (!remote_slab_info.r_addr) {
            common::error("Failed to allocate hugepage with %d pages", aligned_num_pages);
            return nullptr;
        }
        hugepage_addr = (void *)(remote_slab_info.r_addr);
        l_key = remote_slab_info.lkey;
        r_key = remote_slab_info.rkey;
    }
    // If mmap succeeded, return the new slab.
    auto new_slab = new Slab(hugepage_addr, aligned_num_pages, l_key, r_key, node_id_);
    // Update used_pages_.
    mmapped_pages_ += aligned_num_pages;
    free_pages_ += aligned_num_pages;
    // Update pagemap.
    pagemap.insert(reinterpret_cast<uint64_t>(hugepage_addr), reinterpret_cast<uint64_t>(new_slab));

    return new_slab;
}

void PageHeap::split_slab(Slab **slab, uint32_t num_pages, Slab **splits, uint32_t splits_num) {
    DEBUG_ASSERT((*slab)->get_num_pages() >= num_pages * splits_num, "Split slab failed: slab is too small");
    uint64_t start_addr = reinterpret_cast<uint64_t>((*slab)->get_start_addr());
    auto slab_num_pages = (*slab)->get_num_pages();

    // Need to delete the original slab firstly.
    // Because the splits may be the same pointer as slab.
    auto l_key = (*slab)->lkey;
    auto r_key = (*slab)->rkey;
    auto node_id = (*slab)->get_node_id();
    delete *slab;
    *slab = nullptr;
    auto remove_res = pagemap.remove(start_addr);
    if (!remove_res) {
        common::error("Failed to remove the original slab from pagemap");
    }

    // Split the slab into splits_num slabs with num_pages.
    for (uint32_t i = 0; i < splits_num; i++) {
        auto new_slab_start_addr = reinterpret_cast<void *>(start_addr + i * num_pages * mm::page_size_);
        splits[i] = new Slab(new_slab_start_addr, num_pages, l_key, r_key, node_id);
        pagemap.insert(reinterpret_cast<uint64_t>(new_slab_start_addr), reinterpret_cast<uint64_t>(splits[i]));
    }

    if (slab_num_pages == num_pages * splits_num) {
        return;
    }

    // Add back the rest slab.
    auto rest_slab_start_addr = reinterpret_cast<void *>(start_addr + splits_num * num_pages * mm::page_size_);
    auto rest_slab_num_pages = slab_num_pages - num_pages * splits_num;
    auto rest_slab = new Slab(rest_slab_start_addr, rest_slab_num_pages, l_key, r_key, node_id);
    pagemap.insert(reinterpret_cast<uint64_t>(rest_slab_start_addr), reinterpret_cast<uint64_t>(rest_slab));
    if (rest_slab_num_pages > max_small_slab_pages_) {
        free_large_slab_set.insert(rest_slab);
        free_large_slab_num += rest_slab_num_pages;
    } else {
        // Add the rest slab to the free_small_slab_list.
        auto _l = &free_small_slab_lists[rest_slab_num_pages - 1];
        _l->insert_head(rest_slab);
        free_small_slab_nums[rest_slab_num_pages - 1] += rest_slab_num_pages;
    }
}

Slab *PageHeap::find_free_small_slab(uint32_t num_pages) {
    for (uint32_t i = num_pages; i <= max_small_slab_pages_; i++) {
        auto _l = &free_small_slab_lists[i - 1];
        if (!_l->empty()) {
            auto slab = _l->pop_front();
            free_small_slab_nums[i - 1] -= i;
            if (free_small_slab_nums[i - 1] < 0) {
                common::error("Free small slab num is negative: %d", free_small_slab_nums[i - 1]);
                DEBUG_PANIC("Free small slab num is negative");
            }
            DEBUG_ASSERT(slab->get_num_pages() == i, "Find free small slab failed: slab size does not match");
            return slab;
        }
    }
    return nullptr;
}

Slab *PageHeap::try_merge_left_slab(Slab *slab) {
    uint64_t left_neighbor = 0;
    bool found_left = pagemap.find_left_neighborhood_with_limit(reinterpret_cast<uint64_t>(slab->get_start_addr()), &left_neighbor);
    if (!found_left) {
        return slab;
    }
    Slab *left_slab = reinterpret_cast<Slab *>(left_neighbor);
    if (reinterpret_cast<uint64_t>(left_slab->get_start_addr()) + mm::page_size_ * left_slab->get_num_pages() !=
        reinterpret_cast<uint64_t>(slab->get_start_addr())) {
        // if (mmapped_area_->find(reinterpret_cast<uint64_t>(slab->get_start_addr())) == mmapped_area_->end()) {
        //     common::error("Two adjacent slabs are not next to each other, left_slab: %p, num_pages: %d, slab: %p",
        //                   left_slab->get_start_addr(), left_slab->get_num_pages(), slab->get_start_addr());
        //     DEBUG_PANIC("Two adjacent slabs are not next to each other");
        // }
        return slab;
    }
    // If the left slab is not free, return the slab.
    if (left_slab->get_stat() != SlabStatus::FREE) {
        return slab;
    }

    // Merge the two slabs.
    if(slab->lkey != left_slab->lkey) {
        return slab;
    }

    // Merge the two slabs.
    auto new_slab = new Slab(left_slab->get_start_addr(), left_slab->get_num_pages() + slab->get_num_pages(), slab->lkey, slab->rkey, slab->get_node_id());
    pagemap.remove(reinterpret_cast<uint64_t>(left_slab->get_start_addr()));
    pagemap.remove(reinterpret_cast<uint64_t>(slab->get_start_addr()));
    pagemap.insert(reinterpret_cast<uint64_t>(new_slab->get_start_addr()), reinterpret_cast<uint64_t>(new_slab));
    // Find left_slab in free_small_slab_list and free_large_slab_set.
    if (left_slab->get_num_pages() > max_small_slab_pages_) {
        free_large_slab_set.erase(left_slab);
        free_large_slab_num -= left_slab->get_num_pages();
    } else {
        auto _l = &free_small_slab_lists[left_slab->get_num_pages() - 1];
        _l->find_and_remove(left_slab);
        free_small_slab_nums[left_slab->get_num_pages() - 1] -= left_slab->get_num_pages();
        if (free_small_slab_nums[left_slab->get_num_pages() - 1] < 0) {
            common::error("Free small slab num is negative: %d", free_small_slab_nums[left_slab->get_num_pages() - 1]);
            DEBUG_PANIC("Free small slab num is negative");
        }
    }
    delete left_slab;
    delete slab;
    return try_merge_left_slab(new_slab);
}

Slab *PageHeap::try_merge_right_slab(Slab *slab) {
    uint64_t r_neighbor = 0;
    bool found_r = pagemap.find_right_neighborhood_with_limit(reinterpret_cast<uint64_t>(slab->get_start_addr()), &r_neighbor);
    if (!found_r) {
        return slab;
    }
    Slab *r_slab = reinterpret_cast<Slab *>(r_neighbor);
    if (reinterpret_cast<uint64_t>(slab->get_start_addr()) + mm::page_size_ * slab->get_num_pages() !=
        reinterpret_cast<uint64_t>(r_slab->get_start_addr())) {
        // if (mmapped_area_->find(reinterpret_cast<uint64_t>(r_slab->get_start_addr())) == mmapped_area_->end()) {
        //     common::error("Two adjacent slabs are not next to each other");
        //     DEBUG_PANIC("Two adjacent slabs are not next to each other");
        // }
        return slab;
    }
    if (r_slab->get_stat() != SlabStatus::FREE) {
        return slab;
    }

    // Merge the two slabs.
    if(slab->lkey != r_slab->lkey) {
        return slab;
    }

    auto new_slab = new Slab(slab->get_start_addr(), r_slab->get_num_pages() + slab->get_num_pages(), slab->lkey, slab->rkey, slab->get_node_id());
    pagemap.remove(reinterpret_cast<uint64_t>(r_slab->get_start_addr()));
    pagemap.remove(reinterpret_cast<uint64_t>(slab->get_start_addr()));
    pagemap.insert(reinterpret_cast<uint64_t>(new_slab->get_start_addr()), reinterpret_cast<uint64_t>(new_slab));
    // Find left_slab in free_small_slab_list and free_large_slab_set.
    if (r_slab->get_num_pages() > max_small_slab_pages_) {
        free_large_slab_set.erase(r_slab);
        free_large_slab_num -= r_slab->get_num_pages();
    } else {
        auto _l = &free_small_slab_lists[r_slab->get_num_pages() - 1];
        _l->find_and_remove(r_slab);
        free_small_slab_nums[r_slab->get_num_pages() - 1] -= r_slab->get_num_pages();
        if (free_small_slab_nums[r_slab->get_num_pages() - 1] < 0) {
            common::error("Free small slab num is negative: %d", free_small_slab_nums[r_slab->get_num_pages() - 1]);
            DEBUG_PANIC("Free small slab num is negative");
        }
    }
    delete r_slab;
    delete slab;
    return try_merge_right_slab(new_slab);
}

void PageHeap::release_slab(Slab *slab) {
    auto release_slab_lock_res = slab->try_release_slab_lock();
    if (!release_slab_lock_res) {
        common::info("Release slab %p failed, slab is already released by another thread", slab->get_start_addr());
        // Slab will be released by the owner thread.
        return;
    }
    // printf("Release slab %p, thread: %ld, stat : %d\n", slab, pthread_self(), slab->get_stat());
    pthread_spin_lock(&pageheap_lock);
    #if (BREAKDOWN_RELEASE_SLAB)
        // std::chrono::time_point<std::chrono::high_resolution_clock> start;
        // if (node_id_ == -1 && safe::eval == 1) {
        //     start = std::chrono::high_resolution_clock::now();
        // }
    #endif
    stat_check();
    // Find slab in debug_slab_map
    // auto found = debug_slab_map.find(slab);
    // if (found == debug_slab_map.end()) {
    //     common::error("Release slab %p, but it is not found in debug_slab_map", slab);
    //     DEBUG_PANIC("Release slab failed: slab is not found in debug_slab_map");
    //     pthread_spin_unlock(&pageheap_lock);
    //     return;
    // }

    // if (found->second == 0) {
    //     common::error("Release slab %p, but it is already released", slab);
    //     DEBUG_PANIC("Release slab failed: slab is already released");
    //     pthread_spin_unlock(&pageheap_lock);
    //     return;
    // }
    // debug_slab_map[slab] = 0;
    auto slab_stat = slab->get_stat();
    if (slab_stat == SlabStatus::FREE) {
        // Already released, do nothing.
        common::error("Release slab %p, but it is already free", slab->get_start_addr());
        pthread_spin_unlock(&pageheap_lock);
        return;
    }

    if (node_id_ != -1 && (slab_stat == SlabStatus::THREAD_LOCAL || slab_stat == SlabStatus::INVALID)) {
        // If the slab is THREAD_LOCAL or INVALID, we need to release it to remote node.
        // If the slab is REMOTE or PARITY, we can release it directly.
        // if (slab_stat == SlabStatus::THREAD_LOCAL) {
        //     common::error("Release slab %p, but it is THREAD_LOCAL", slab->get_start_addr());
        //     DEBUG_PANIC("Release slab failed: slab is THREAD_LOCAL");
        //     pthread_spin_unlock(&pageheap_lock);
        //     return;
        // }
    }

    slab->set_stat(SlabStatus::FREE);
    free_pages_ += slab->get_num_pages();
    used_pages_ -= slab->get_num_pages();
    release_amou += slab->get_num_pages();
    Slab *merged_slab = nullptr;
    if (node_id_ == -1) {
        merged_slab = merge_adjacent_slabs(slab);
    } else {
        merged_slab = slab;
    }
    if (merged_slab->get_num_pages() > max_small_slab_pages_) {
        free_large_slab_set.insert(merged_slab);
        free_large_slab_num += merged_slab->get_num_pages();
    } else {
        auto _l = &free_small_slab_lists[merged_slab->get_num_pages() - 1];
        _l->insert_head(merged_slab);
        free_small_slab_nums[merged_slab->get_num_pages() - 1] += merged_slab->get_num_pages();
    }
    stat_check();
    pthread_spin_unlock(&pageheap_lock);
    #if (BREAKDOWN_RELEASE_SLAB)
        // if (node_id_ == -1 && safe::eval == 1) {
        //     auto end2 = std::chrono::high_resolution_clock::now();
        //     auto duration2 = std::chrono::duration_cast<std::chrono::nanoseconds>(end2 - start);
        //     merge_and_release += duration2.count();
        //     release_called_times++;
        // }
    #endif
}

Slab *PageHeap::merge_adjacent_slabs(Slab *slab) {
    Slab *new_slab = try_merge_left_slab(slab);
    return try_merge_right_slab(new_slab);
}

bool PageHeap::check_pagemap_integrity() {
    auto first_key = pagemap.get_first_key();
    Slab *prev_slab = nullptr;
    for (uint64_t key = first_key; key != 0; key = pagemap.get_next_key(key)) {
        uint64_t value = 0;
        if (!pagemap.get(key, value)) {
            common::error("Failed to get value for key %lu", key);
            return false;
        }
        Slab *slab = reinterpret_cast<Slab *>(value);
        if (slab->get_start_addr() != reinterpret_cast<void *>(key)) {
            common::error("Key %lu does not match the start address of the slab", key);
            return false;
        }

        if (prev_slab != nullptr
            && reinterpret_cast<uint64_t>(prev_slab->get_start_addr())
            + mm::page_size_ * prev_slab->get_num_pages() ==
             reinterpret_cast<uint64_t>(slab->get_start_addr())) {
            common::error("Two adjacent slabs are not merged");
            return false;
        }
    }
    return true;
}

} // namespace mm
