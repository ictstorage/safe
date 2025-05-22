#pragma once

#include <tbb/concurrent_hash_map.h>
#include <atomic>
#include <tbb/concurrent_unordered_map.h>

namespace common {

enum class ObtainRetCode{
    SUCCESS = 0,
    NOT_FOUND = 1,
    LOCKED = 2,
};

template <typename K, typename V>
class ConcurrentMap {
 private:
    std::atomic_int _size{0};
    struct ValueWrapper {
        V value;
        bool is_deleted;

        ValueWrapper(const V& v) : value(v), is_deleted(false) {}

        bool mark_deleted() {
            // Atomically mark the value as deleted
            bool expected = false;
            return reinterpret_cast<std::atomic<bool>&>(is_deleted).compare_exchange_strong(expected, true);
        }

        bool mark_valid() {
            // Atomically mark the value as valid
            bool expected = true;
            return reinterpret_cast<std::atomic<bool>&>(is_deleted).compare_exchange_strong(expected, false);
        }

        bool is_valid() {
            return reinterpret_cast<std::atomic<bool>&>(is_deleted).load() == false;
        }
    };

    using HashMapType = tbb::concurrent_unordered_map<K, ValueWrapper>;
    HashMapType map_;

 public:
    ConcurrentMap() = default;
    ~ConcurrentMap() = default;

    bool insert(const K& key, const V& value) {
        auto result = map_.insert(std::make_pair(key, ValueWrapper(value)));
        if (result.second) {
            _size++;
            return true;
        }

        auto& wrapper = result.first->second;
        bool was_deleted = wrapper.mark_valid();
        if (was_deleted) {
            wrapper.value = value;
            _size++;
            return true;
        }

        return false;
    }

    bool find(const K& key, V& value) {
        auto it = map_.find(key);
        if (it != map_.end()) {
            auto& wrapper = it->second;
            if (wrapper.is_valid()) {
                value = wrapper.value;
                return true;
            }
        }
        return false;
    }

    bool remove(const K& key) {
        auto it = map_.find(key);
        if (it != map_.end()) {
            auto& wrapper = it->second;
            return wrapper.mark_deleted();
        }
        return false;
    }

    // Return 0 if the key is not found
    // Return 1 if the key is found and obtain failed
    // Return 2 if the key is found and obtain succeeded
    ObtainRetCode obtain(const K& key, V& value) {
        auto it = map_.find(key);
        if (it != map_.end()) {
            auto& wrapper = it->second;
            if (wrapper.mark_deleted()) {
                value = wrapper.value;
                return ObtainRetCode::SUCCESS;
            }
            return ObtainRetCode::LOCKED;
        }
        return ObtainRetCode::NOT_FOUND;
    }

    void clear() {
        map_.clear();
    }

    size_t size() const {
        return map_.size();
    }

    bool empty() const {
        return map_.empty();
    }

};

}  // namespace common