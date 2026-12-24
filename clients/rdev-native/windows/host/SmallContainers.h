#pragma once

#include <cstddef>
#include <initializer_list>
#include <utility>
#include <vector>

namespace tv {

template <class Iter, class Comp>
inline void insertionSort(Iter first, Iter last, Comp comp) {
    if (first == last) return;
    for (auto it = first + 1; it != last; ++it) {
        auto val = std::move(*it);
        auto cur = it;
        while (cur != first && comp(val, *(cur - 1))) {
            *cur = std::move(*(cur - 1));
            --cur;
        }
        *cur = std::move(val);
    }
}

template <class Iter>
inline void insertionSort(Iter first, Iter last) {
    insertionSort(first, last, [](const auto& a, const auto& b) { return a < b; });
}

template <class T>
inline bool containsValue(const std::vector<T>& vec, const T& value) {
    for (const auto& item : vec) {
        if (item == value) return true;
    }
    return false;
}

template <class T>
inline bool insertUnique(std::vector<T>& vec, T value) {
    if (containsValue(vec, value)) return false;
    vec.push_back(std::move(value));
    return true;
}

// Flat vector-backed map for small collections, avoiding std::map / std::unordered_map
// template code bloat while preserving drop-in lookup/iteration/erase ergonomics.
template <class K, class V>
class FlatMap {
public:
    using value_type = std::pair<K, V>;
    using iterator = typename std::vector<value_type>::iterator;
    using const_iterator = typename std::vector<value_type>::const_iterator;

    FlatMap() = default;
    FlatMap(std::initializer_list<value_type> init) {
        items_.reserve(init.size());
        for (const auto& kv : init) {
            try_emplace(kv.first, kv.second);
        }
    }

    iterator begin() { return items_.begin(); }
    iterator end() { return items_.end(); }
    const_iterator begin() const { return items_.begin(); }
    const_iterator end() const { return items_.end(); }

    bool empty() const { return items_.empty(); }
    size_t size() const { return items_.size(); }
    void clear() { items_.clear(); }

    iterator find(const K& key) {
        for (auto it = items_.begin(); it != items_.end(); ++it) {
            if (it->first == key) return it;
        }
        return items_.end();
    }

    const_iterator find(const K& key) const {
        for (auto it = items_.begin(); it != items_.end(); ++it) {
            if (it->first == key) return it;
        }
        return items_.end();
    }

    bool contains(const K& key) const { return find(key) != items_.end(); }
    size_t count(const K& key) const { return contains(key) ? 1 : 0; }

    V& operator[](const K& key) {
        if (auto it = find(key); it != items_.end()) return it->second;
        items_.emplace_back(key, V{});
        return items_.back().second;
    }

    V& operator[](K&& key) {
        if (auto it = find(key); it != items_.end()) return it->second;
        items_.emplace_back(std::move(key), V{});
        return items_.back().second;
    }

    template <class... Args>
    std::pair<iterator, bool> try_emplace(const K& key, Args&&... args) {
        if (auto it = find(key); it != items_.end()) return {it, false};
        items_.emplace_back(key, V(std::forward<Args>(args)...));
        return {items_.end() - 1, true};
    }

    template <class... Args>
    std::pair<iterator, bool> try_emplace(K&& key, Args&&... args) {
        if (auto it = find(key); it != items_.end()) return {it, false};
        items_.emplace_back(std::move(key), V(std::forward<Args>(args)...));
        return {items_.end() - 1, true};
    }

    std::pair<iterator, bool> emplace(K key, V value) {
        return try_emplace(std::move(key), std::move(value));
    }

    iterator erase(iterator it) { return items_.erase(it); }

    size_t erase(const K& key) {
        auto it = find(key);
        if (it == items_.end()) return 0;
        items_.erase(it);
        return 1;
    }

private:
    std::vector<value_type> items_;
};

} // namespace tv
