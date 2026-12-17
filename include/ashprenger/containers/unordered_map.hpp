// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// unordered_map<K, V>: an inheritable wrapper of std::unordered_map with optional transparent lookup.

#ifndef ASHPRENGER_UNORDERED_MAP_HPP
#define ASHPRENGER_UNORDERED_MAP_HPP

#include <algorithm>
#include <concepts>
#include <unordered_map>
#include <utility>
#include <initializer_list>
#include <functional>
#include <iterator>
#include <memory>
#include <type_traits>

namespace ashprenger {
    // A lookup by another key type (std::string_view for a map of std::string) is possible only with a transparent
    // hash and equality: the concept says so instead of a compile error somewhere inside the standard library
    namespace container_detail {
        template <typename Map, typename Key>
        concept transparent_lookup = !std::same_as<std::remove_cvref_t<Key>, typename Map::iterator>
            && !std::same_as<std::remove_cvref_t<Key>, typename Map::const_iterator>
            && requires(const Map& map, const Key& key) {
                { map.find(key) } -> std::same_as<typename Map::const_iterator>;
                map.count(key);
                map.contains(key);
                map.equal_range(key);
            };
    }

    template <
        typename Key,
        typename T,
        typename Hash = std::hash<Key>,
        typename KeyEqual = std::equal_to<Key>,
        typename Allocator = std::allocator<std::pair<const Key, T>>
    >
    // Inheritable std::unordered_map wrapper. The storage is the protected map_ member; underlying() exposes
    // the standard container for interoperability. Transparent lookup is available when Hash/KeyEqual are
    // transparent (string_hash for JSON names).
    class unordered_map {
    public:
        using map_t = std::unordered_map<Key, T, Hash, KeyEqual, Allocator>;
        
        using key_type               = map_t::key_type;
        using mapped_type            = map_t::mapped_type;
        using value_type             = map_t::value_type;
        using size_type              = map_t::size_type;
        using difference_type        = map_t::difference_type;
        using hasher                 = map_t::hasher;
        using key_equal              = map_t::key_equal;
        using allocator_type         = map_t::allocator_type;
        using reference              = map_t::reference;
        using const_reference        = map_t::const_reference;
        using pointer                = map_t::pointer;
        using const_pointer          = map_t::const_pointer;
        using iterator               = map_t::iterator;
        using const_iterator         = map_t::const_iterator;
        using local_iterator         = map_t::local_iterator;
        using const_local_iterator   = map_t::const_local_iterator;
        using node_type              = map_t::node_type;
        using insert_return_type     = map_t::insert_return_type;

    protected:
         map_t map_;

    public:
        // ---- constructors / assignment ----------------------------------------------------------------
        unordered_map() = default;

        explicit unordered_map(size_type bucket_count,
                                     const Hash& hash = Hash(),
                                     const KeyEqual& equal = KeyEqual(),
                                     const Allocator& alloc = Allocator()) : map_(bucket_count, hash, equal, alloc) {}

        unordered_map(size_type bucket_count, const Allocator& alloc) : map_(bucket_count, alloc) {}
        unordered_map(size_type bucket_count, const Hash& hash, const Allocator& alloc) : map_(bucket_count, hash, alloc) {}
        explicit unordered_map(const Allocator& alloc) : map_(alloc) {}

        template <typename InputIt>
        unordered_map(InputIt first, InputIt last,
                            size_type bucket_count = 0,
                            const Hash& hash = Hash(),
                            const KeyEqual& equal = KeyEqual(),
                            const Allocator& alloc = Allocator()) : map_(first, last, bucket_count, hash, equal, alloc) {}

        template <typename InputIt>
        unordered_map(InputIt first, InputIt last, size_type bucket_count, const Allocator& alloc)
            : map_(first, last, bucket_count, alloc) {}

        template <typename InputIt>
        unordered_map(InputIt first, InputIt last, size_type bucket_count, const Hash& hash, const Allocator& alloc)
            : map_(first, last, bucket_count, hash, alloc) {}

        unordered_map(const unordered_map& other) : map_(other.map_) {}
        unordered_map(const unordered_map& other, const Allocator& alloc) : map_(other.map_, alloc) {}
        unordered_map(unordered_map&& other) noexcept : map_(std::move(other.map_)) {}
        unordered_map(unordered_map&& other, const Allocator& alloc) : map_(std::move(other.map_), alloc) {}

        unordered_map(std::initializer_list<value_type> init,
                            size_type bucket_count = 0,
                            const Hash& hash = Hash(),
                            const KeyEqual& equal = KeyEqual(),
                            const Allocator& alloc = Allocator()) : map_(init, bucket_count, hash, equal, alloc) {}

        unordered_map(std::initializer_list<value_type> init, size_type bucket_count, const Allocator& alloc)
            : map_(init, bucket_count, alloc) {}
        unordered_map(std::initializer_list<value_type> init, size_type bucket_count, const Hash& hash, const Allocator& alloc)
            : map_(init, bucket_count, hash, alloc) {}

        virtual ~unordered_map() = default;

        unordered_map& operator=(const unordered_map&) = default;
        unordered_map& operator=(unordered_map&&) noexcept = default;
        unordered_map& operator=(std::initializer_list<value_type> i_list) {
            map_ = i_list;
            return *this;
        }

        // ---- iterators, size and capacity -------------------------------------------------------------
        allocator_type get_allocator() const noexcept { return map_.get_allocator(); }
        
        iterator begin() noexcept { return map_.begin(); }
        const_iterator begin() const noexcept { return map_.begin(); }
        const_iterator cbegin() const noexcept { return map_.cbegin(); }

        iterator end() noexcept { return map_.end(); }
        const_iterator end() const noexcept { return map_.end(); }
        const_iterator cend() const noexcept { return map_.cend(); }

        [[nodiscard]] bool empty() const noexcept { return map_.empty(); }
        size_type size() const noexcept { return map_.size(); }
        size_type max_size() const noexcept { return map_.max_size(); }

        void clear() noexcept { map_.clear(); }

        // ---- modifiers --------------------------------------------------------------------------------
        std::pair<iterator, bool> insert(const value_type& value) { return map_.insert(value); }
        std::pair<iterator, bool> insert(value_type&& value) { return map_.insert(std::move(value)); }

        template <typename P>
        std::pair<iterator, bool> insert(P&& value) { return map_.insert(std::forward<P>(value)); }

        iterator insert(const_iterator hint, const value_type& value) { return map_.insert(hint, value); }
        iterator insert(const_iterator hint, value_type&& value) { return map_.insert(hint, std::move(value)); }

        template <typename P>
        iterator insert(const_iterator hint, P&& value) { return map_.insert(hint, std::forward<P>(value)); }

        template <typename InputIt>
        void insert(InputIt first, InputIt last) { map_.insert(first, last); }

        void insert(std::initializer_list<value_type> i_list) { map_.insert(i_list); }

        insert_return_type insert(node_type&& nh) { return map_.insert(std::move(nh)); }
        iterator insert(const_iterator hint, node_type&& nh) { return map_.insert(hint, std::move(nh)); }

        template <typename M>
        std::pair<iterator, bool> insert_or_assign(const Key& k, M&& obj) {
            return map_.insert_or_assign(k, std::forward<M>(obj));
        }

        template <typename M>
        std::pair<iterator, bool> insert_or_assign(Key&& k, M&& obj) {
            return map_.insert_or_assign(std::move(k), std::forward<M>(obj));
        }

        template <typename M>
        iterator insert_or_assign(const_iterator hint, const Key& k, M&& obj) {
            return map_.insert_or_assign(hint, k, std::forward<M>(obj));
        }

        template <typename M>
        iterator insert_or_assign(const_iterator hint, Key&& k, M&& obj) {
            return map_.insert_or_assign(hint, std::move(k), std::forward<M>(obj));
        }

        template <typename... Args>
        std::pair<iterator, bool> emplace(Args&&... args) {
            return map_.emplace(std::forward<Args>(args)...);
        }

        template <typename... Args>
        iterator emplace_hint(const_iterator hint, Args&&... args) {
            return map_.emplace_hint(hint, std::forward<Args>(args)...);
        }

        template <typename... Args>
        std::pair<iterator, bool> try_emplace(const Key& k, Args&&... args) {
            return map_.try_emplace(k, std::forward<Args>(args)...);
        }

        template <typename... Args>
        std::pair<iterator, bool> try_emplace(Key&& k, Args&&... args) {
            return map_.try_emplace(std::move(k), std::forward<Args>(args)...);
        }

        template <typename... Args>
        iterator try_emplace(const_iterator hint, const Key& k, Args&&... args) {
            return map_.try_emplace(hint, k, std::forward<Args>(args)...);
        }

        template <typename... Args>
        iterator try_emplace(const_iterator hint, Key&& k, Args&&... args) {
            return map_.try_emplace(hint, std::move(k), std::forward<Args>(args)...);
        }

        iterator erase(iterator pos) { return map_.erase(pos); }
        iterator erase(const_iterator pos) { return map_.erase(pos); }
        iterator erase(const_iterator first, const_iterator last) { return map_.erase(first, last); }
        size_type erase(const Key& key) { return map_.erase(key); }

        // C5: heterogeneous erase and extract: the concept keeps them away from the iterators
        template <typename K> requires container_detail::transparent_lookup<map_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        size_type erase(const K& key) {
            const auto it = map_.find(key);
            if (it == map_.end()) return 0;
            map_.erase(it);
            return 1;
        }

        void swap(unordered_map& other) noexcept(noexcept(map_.swap(other.map_))) {
            map_.swap(other.map_);
        }

        node_type extract(const_iterator position) { return map_.extract(position); }
        node_type extract(const Key& k) { return map_.extract(k); }

        template <typename K> requires container_detail::transparent_lookup<map_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        node_type extract(const K& key) {
            const auto it = map_.find(key);
            return it == map_.end() ? node_type {} : map_.extract(it);
        }

        template <typename H2, typename P2>
        void merge(std::unordered_map<Key, T, H2, P2, Allocator>& source) { map_.merge(source); }

        template <typename H2, typename P2>
        void merge(std::unordered_map<Key, T, H2, P2, Allocator>&& source) { map_.merge(std::move(source)); }

        // The specializations of this wrapper differ in the hash and the equality: the member of one of them is
        // reached through underlying() (protected + another specialization would not compile, C1)
        template <typename H2, typename P2>
        void merge(unordered_map<Key, T, H2, P2, Allocator>& source) { map_.merge(source.underlying()); }

        template <typename H2, typename P2>
        void merge(unordered_map<Key, T, H2, P2, Allocator>&& source) { map_.merge(std::move(source.underlying())); }

        map_t& underlying() noexcept { return map_; }
        const map_t& underlying() const noexcept { return map_; }

        // ---- lookup -----------------------------------------------------------------------------------
        T& at(const Key& key) { return map_.at(key); }
        const T& at(const Key& key) const { return map_.at(key); }

        T& operator[](const Key& key) { return map_[key]; }
        T& operator[](Key&& key) { return map_[std::move(key)]; }

        size_type count(const Key& key) const { return map_.count(key); }

        // A lookup by string_view (or another key that the hash accepts): only where the hash is transparent (C2)
        template <typename K> requires container_detail::transparent_lookup<map_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        size_type count(const K& key) const { return map_.count(key); }

        iterator find(const Key& key) { return map_.find(key); }
        const_iterator find(const Key& key) const { return map_.find(key); }

        template <typename K> requires container_detail::transparent_lookup<map_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        iterator find(const K& key) { return map_.find(key); }

        template <typename K> requires container_detail::transparent_lookup<map_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        const_iterator find(const K& key) const { return map_.find(key); }

        bool contains(const Key& key) const { return map_.contains(key); }

        template <typename K> requires container_detail::transparent_lookup<map_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        bool contains(const K& key) const { return map_.contains(key); }

        std::pair<iterator, iterator> equal_range(const Key& key) { return map_.equal_range(key); }
        std::pair<const_iterator, const_iterator> equal_range(const Key& key) const { return map_.equal_range(key); }

        template <typename K> requires container_detail::transparent_lookup<map_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        std::pair<iterator, iterator> equal_range(const K& key) { return map_.equal_range(key); }

        template <typename K> requires container_detail::transparent_lookup<map_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        std::pair<const_iterator, const_iterator> equal_range(const K& key) const { return map_.equal_range(key); }
       
        local_iterator begin(size_type n) { return map_.begin(n); }
        const_local_iterator begin(size_type n) const { return map_.begin(n); }
        const_local_iterator cbegin(size_type n) const { return map_.cbegin(n); }
        local_iterator end(size_type n) { return map_.end(n); }
        const_local_iterator end(size_type n) const { return map_.end(n); }
        const_local_iterator cend(size_type n) const { return map_.cend(n); }
        size_type bucket_count() const noexcept { return map_.bucket_count(); }
        size_type max_bucket_count() const noexcept { return map_.max_bucket_count(); }
        size_type bucket_size(size_type n) const { return map_.bucket_size(n); }
        size_type bucket(const Key& key) const { return map_.bucket(key); }

        [[nodiscard]] float load_factor() const noexcept { return map_.load_factor(); }
        [[nodiscard]] float max_load_factor() const noexcept { return map_.max_load_factor(); }
        void max_load_factor(float ml) { map_.max_load_factor(ml); }
        void rehash(size_type count) { map_.rehash(count); }
        void reserve(size_type count) { map_.reserve(count); }

        hasher hash_function() const { return map_.hash_function(); }
        key_equal key_eq() const { return map_.key_eq(); }

        friend bool operator==(const unordered_map& lhs, const unordered_map& rhs) {
            return lhs.map_ == rhs.map_;
        }
        friend bool operator!=(const unordered_map& lhs, const unordered_map& rhs) {
            return lhs.map_ != rhs.map_;
        }

        friend void swap(unordered_map& lhs, unordered_map& rhs) noexcept(noexcept(lhs.swap(rhs))) {
            lhs.swap(rhs);
        }

        // std::erase_if(map, pred) (C3)
        template <typename Pred>
        friend size_type erase_if(unordered_map& container, Pred pred) {
            return std::erase_if(container.map_, std::move(pred));
        }
    };

    // C6: the deduction guides of the forms with size_type / Hash / KeyEqual / Allocator (the types of the
    // arguments are deduced where they are given; the defaults are the usual ones). The constraints tell a hash, an
    // equality and an allocator apart, so an overload with an allocator is not deduced as one with a hash.
    template <typename K, typename V,
              typename Hash = std::hash<std::remove_const_t<K>>,
              typename KeyEqual = std::equal_to<std::remove_const_t<K>>,
              typename Allocator = std::allocator<std::pair<const std::remove_const_t<K>, V>>>
        requires std::invocable<const Hash&, const std::remove_const_t<K>&>
              && std::invocable<const KeyEqual&, const std::remove_const_t<K>&, const std::remove_const_t<K>&>
              && requires { typename Allocator::value_type; }
    unordered_map(std::initializer_list<std::pair<K, V>>, std::size_t = 0, Hash = Hash(), KeyEqual = KeyEqual(), Allocator = Allocator())
        -> unordered_map<std::remove_const_t<K>, V, Hash, KeyEqual, Allocator>;

    template <typename K, typename V, typename Allocator>
        requires requires { typename Allocator::value_type; }
    unordered_map(std::initializer_list<std::pair<K, V>>, std::size_t, Allocator)
        -> unordered_map<std::remove_const_t<K>, V, std::hash<std::remove_const_t<K>>, std::equal_to<std::remove_const_t<K>>, Allocator>;

    template <typename K, typename V, typename Hash, typename Allocator>
        requires std::invocable<const Hash&, const std::remove_const_t<K>&>
              && requires { typename Allocator::value_type; }
    unordered_map(std::initializer_list<std::pair<K, V>>, std::size_t, Hash, Allocator)
        -> unordered_map<std::remove_const_t<K>, V, Hash, std::equal_to<std::remove_const_t<K>>, Allocator>;

    template <typename InputIt,
              typename Key = std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::first_type>,
              typename V = std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::second_type>,
              typename Hash = std::hash<Key>, typename KeyEqual = std::equal_to<Key>,
              typename Allocator = std::allocator<std::pair<const Key, V>>>
        requires std::invocable<const Hash&, const Key&>
              && std::invocable<const KeyEqual&, const Key&, const Key&>
              && requires { typename Allocator::value_type; }
    unordered_map(InputIt, InputIt, std::size_t = 0, Hash = Hash(), KeyEqual = KeyEqual(), Allocator = Allocator())
        -> unordered_map<Key, V, Hash, KeyEqual, Allocator>;

    template <typename InputIt, typename Allocator,
              typename Key = std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::first_type>,
              typename V = std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::second_type>>
        requires requires { typename Allocator::value_type; }
    unordered_map(InputIt, InputIt, std::size_t, Allocator)
        -> unordered_map<Key, V, std::hash<Key>, std::equal_to<Key>, Allocator>;

    template <typename InputIt, typename Hash, typename Allocator,
              typename Key = std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::first_type>,
              typename V = std::remove_const_t<typename std::iterator_traits<InputIt>::value_type::second_type>>
        requires std::invocable<const Hash&, const Key&>
              && requires { typename Allocator::value_type; }
    unordered_map(InputIt, InputIt, std::size_t, Hash, Allocator)
        -> unordered_map<Key, V, Hash, std::equal_to<Key>, Allocator>;
}
#endif //ASHPRENGER_UNORDERED_MAP_HPP