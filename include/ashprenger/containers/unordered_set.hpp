// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// unordered_set<T>: an inheritable wrapper of std::unordered_set with optional transparent lookup.

#ifndef ASHPRENGER_UNORDERED_SET_HPP
#define ASHPRENGER_UNORDERED_SET_HPP

#include <unordered_set>
#include <algorithm>
#include <concepts>
#include <utility>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <functional>
#include <type_traits>

namespace ashprenger {
    namespace set_detail {
        // A lookup by another key type is possible only with a transparent hash and equality
        template <typename Set, typename Key>
        concept transparent_lookup = !std::same_as<std::remove_cvref_t<Key>, typename Set::iterator>
            && !std::same_as<std::remove_cvref_t<Key>, typename Set::const_iterator>
            && requires(const Set& set, const Key& key) {
                { set.find(key) } -> std::same_as<typename Set::const_iterator>;
                set.count(key);
                set.contains(key);
            };
    }
    template <
        typename Key,
        typename Hash = std::hash<Key>,
        typename KeyEqual = std::equal_to<Key>,
        typename Allocator = std::allocator<Key>
    >
    // Inheritable std::unordered_set wrapper. The storage is the protected set_ member; underlying() exposes
    // the standard container. Transparent lookup is available when Hash/KeyEqual are transparent.
    class unordered_set {
    public:
        using unordered_set_t = std::unordered_set<Key, Hash, KeyEqual, Allocator>;

        using key_type             = unordered_set_t::key_type;
        using value_type           = unordered_set_t::value_type;
        using size_type            = unordered_set_t::size_type;
        using difference_type      = unordered_set_t::difference_type;
        using hasher               = unordered_set_t::hasher;
        using key_equal            = unordered_set_t::key_equal;
        using allocator_type       = unordered_set_t::allocator_type;
        using reference            = unordered_set_t::reference;
        using const_reference      = unordered_set_t::const_reference;
        using pointer              = unordered_set_t::pointer;
        using const_pointer        = unordered_set_t::const_pointer;
        using iterator             = unordered_set_t::iterator;
        using const_iterator       = unordered_set_t::const_iterator;
        using local_iterator       = unordered_set_t::local_iterator;
        using const_local_iterator = unordered_set_t::const_local_iterator;
        using node_type            = unordered_set_t::node_type;
        using insert_return_type   = unordered_set_t::insert_return_type;

    protected:
        unordered_set_t set_;

    public:
        // ---- constructors / assignment ----------------------------------------------------------------
        unordered_set() = default;

        explicit unordered_set(size_type bucket_count,
                                     const Hash& hash = Hash(),
                                     const KeyEqual& equal = KeyEqual(),
                                     const Allocator& alloc = Allocator())
            : set_(bucket_count, hash, equal, alloc) {}

        unordered_set(size_type bucket_count, const Allocator& alloc)
            : set_(bucket_count, alloc) {}

        unordered_set(size_type bucket_count, const Hash& hash, const Allocator& alloc)
            : set_(bucket_count, hash, alloc) {}

        explicit unordered_set(const Allocator& alloc)
            : set_(alloc) {}

        template <typename InputIt>
        unordered_set(InputIt first, InputIt last,
                            size_type bucket_count = 0,
                            const Hash& hash = Hash(),
                            const KeyEqual& equal = KeyEqual(),
                            const Allocator& alloc = Allocator())
            : set_(first, last, bucket_count, hash, equal, alloc) {}

        template <typename InputIt>
        unordered_set(InputIt first, InputIt last, size_type bucket_count, const Allocator& alloc)
            : set_(first, last, bucket_count, alloc) {}

        template <typename InputIt>
        unordered_set(InputIt first, InputIt last, size_type bucket_count, const Hash& hash, const Allocator& alloc)
            : set_(first, last, bucket_count, hash, alloc) {}

        unordered_set(const unordered_set&) = default;
        unordered_set(const unordered_set& other, const Allocator& alloc)
            : set_(other.set_, alloc) {}

        unordered_set(unordered_set&&) noexcept = default;
        unordered_set(unordered_set&& other, const Allocator& alloc)
            : set_(std::move(other.set_), alloc) {}

        unordered_set(std::initializer_list<value_type> init,
                            size_type bucket_count = 0,
                            const Hash& hash = Hash(),
                            const KeyEqual& equal = KeyEqual(),
                            const Allocator& alloc = Allocator())
            : set_(init, bucket_count, hash, equal, alloc) {}

        unordered_set(std::initializer_list<value_type> init, size_type bucket_count, const Allocator& alloc)
            : set_(init, bucket_count, alloc) {}

        unordered_set(std::initializer_list<value_type> init, size_type bucket_count, const Hash& hash, const Allocator& alloc)
            : set_(init, bucket_count, hash, alloc) {}

        unordered_set(const unordered_set_t& s) : set_(s) {}
        unordered_set(unordered_set_t&& s) noexcept : set_(std::move(s)) {}

        virtual ~unordered_set() = default;


        unordered_set& operator=(const unordered_set&) = default;
        unordered_set& operator=(unordered_set&&) noexcept = default;

        unordered_set& operator=(std::initializer_list<value_type> i_list) {
            set_ = i_list;
            return *this;
        }

        allocator_type get_allocator() const noexcept {
            return set_.get_allocator();
        }

        // ---- iterators and capacity -------------------------------------------------------------------
        iterator begin() noexcept { return set_.begin(); }
        const_iterator begin() const noexcept { return set_.begin(); }
        const_iterator cbegin() const noexcept { return set_.cbegin(); }

        iterator end() noexcept { return set_.end(); }
        const_iterator end() const noexcept { return set_.end(); }
        const_iterator cend() const noexcept { return set_.cend(); }


        [[nodiscard]] bool empty() const noexcept { return set_.empty(); }
        size_type size() const noexcept { return set_.size(); }
        size_type max_size() const noexcept { return set_.max_size(); }

        void clear() noexcept { set_.clear(); }

        // ---- modifiers --------------------------------------------------------------------------------
        std::pair<iterator, bool> insert(const value_type& value) {
            return set_.insert(value);
        }

        std::pair<iterator, bool> insert(value_type&& value) {
            return set_.insert(std::move(value));
        }

        iterator insert(const_iterator hint, const value_type& value) {
            return set_.insert(hint, value);
        }

        iterator insert(const_iterator hint, value_type&& value) {
            return set_.insert(hint, std::move(value));
        }

        template <typename InputIt>
        void insert(InputIt first, InputIt last) {
            set_.insert(first, last);
        }

        void insert(std::initializer_list<value_type> i_list) {
            set_.insert(i_list);
        }

        insert_return_type insert(node_type&& nh) {
            return set_.insert(std::move(nh));
        }

        iterator insert(const_iterator hint, node_type&& nh) {
            return set_.insert(hint, std::move(nh));
        }

        template <typename... Args>
        std::pair<iterator, bool> emplace(Args&&... args) {
            return set_.emplace(std::forward<Args>(args)...);
        }

        template <typename... Args>
        iterator emplace_hint(const_iterator hint, Args&&... args) {
            return set_.emplace_hint(hint, std::forward<Args>(args)...);
        }

        iterator erase(iterator pos) requires (!std::same_as<iterator, const_iterator>) { return set_.erase(pos); }
        iterator erase(const_iterator pos) { return set_.erase(pos); }
        iterator erase(const_iterator first, const_iterator last) { return set_.erase(first, last); }
        size_type erase(const Key& key) { return set_.erase(key); }

        template <typename K> requires set_detail::transparent_lookup<unordered_set_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        size_type erase(const K& x) {
            const auto it = set_.find(x);
            if (it == set_.end()) return 0;
            set_.erase(it);
            return 1;
        }

        void swap(unordered_set& other) noexcept(noexcept(set_.swap(other.set_))) {
            set_.swap(other.set_);
        }

        node_type extract(const_iterator position) {
            return set_.extract(position);
        }

        node_type extract(const Key& k) {
            return set_.extract(k);
        }

        template <typename K> requires set_detail::transparent_lookup<unordered_set_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        node_type extract(const K& x) {
            const auto it = set_.find(x);
            return it == set_.end() ? node_type {} : set_.extract(it);
        }

        template <typename H2, typename P2>
        void merge(unordered_set<Key, H2, P2, Allocator>& source) {
            set_.merge(source.underlying());
        }

        template <typename H2, typename P2>
        void merge(unordered_set<Key, H2, P2, Allocator>&& source) {
            set_.merge(std::move(source.underlying()));
        }

        template <typename H2, typename P2>
        void merge(std::unordered_set<Key, H2, P2, Allocator>& source) {
            set_.merge(source);
        }

        template <typename H2, typename P2>
        void merge(std::unordered_set<Key, H2, P2, Allocator>&& source) {
            set_.merge(std::move(source));
        }

        // ---- lookup -----------------------------------------------------------------------------------
        size_type count(const Key& key) const { return set_.count(key); }

        template <typename K> requires set_detail::transparent_lookup<unordered_set_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        size_type count(const K& x) const { return set_.count(x); }

        iterator find(const Key& key) { return set_.find(key); }
        const_iterator find(const Key& key) const { return set_.find(key); }

        template <typename K> requires set_detail::transparent_lookup<unordered_set_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        iterator find(const K& x) { return set_.find(x); }

        template <typename K> requires set_detail::transparent_lookup<unordered_set_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        const_iterator find(const K& x) const { return set_.find(x); }

        bool contains(const Key& key) const { return set_.contains(key); }

        template <typename K> requires set_detail::transparent_lookup<unordered_set_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        bool contains(const K& x) const { return set_.contains(x); }

        std::pair<iterator, iterator> equal_range(const Key& key) {
            return set_.equal_range(key);
        }

        std::pair<const_iterator, const_iterator> equal_range(const Key& key) const {
            return set_.equal_range(key);
        }

        template <typename K> requires set_detail::transparent_lookup<unordered_set_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        std::pair<iterator, iterator> equal_range(const K& x) {
            return set_.equal_range(x);
        }

        template <typename K> requires set_detail::transparent_lookup<unordered_set_t, K>
            && (!std::same_as<std::remove_cvref_t<K>, Key>)
        std::pair<const_iterator, const_iterator> equal_range(const K& x) const {
            return set_.equal_range(x);
        }

        local_iterator begin(size_type n) { return set_.begin(n); }
        const_local_iterator begin(size_type n) const { return set_.begin(n); }
        const_local_iterator cbegin(size_type n) const { return set_.cbegin(n); }
        local_iterator end(size_type n) { return set_.end(n); }
        const_local_iterator end(size_type n) const { return set_.end(n); }
        const_local_iterator cend(size_type n) const { return set_.cend(n); }
        size_type bucket_count() const noexcept { return set_.bucket_count(); }
        size_type max_bucket_count() const noexcept { return set_.max_bucket_count(); }
        size_type bucket_size(size_type n) const { return set_.bucket_size(n); }
        size_type bucket(const Key& key) const { return set_.bucket(key); }

        [[nodiscard]] float load_factor() const noexcept { return set_.load_factor(); }
        [[nodiscard]] float max_load_factor() const noexcept { return set_.max_load_factor(); }
        void max_load_factor(float ml) { set_.max_load_factor(ml); }
        void rehash(size_type count) { set_.rehash(count); }
        void reserve(size_type count) { set_.reserve(count); }

        hasher hash_function() const { return set_.hash_function(); }
        key_equal key_eq() const { return set_.key_eq(); }

        unordered_set_t& underlying() noexcept { return set_; }
        const unordered_set_t& underlying() const noexcept { return set_; }

        friend bool operator==(const unordered_set& lhs, const unordered_set& rhs) {
            return lhs.set_ == rhs.set_;
        }

        friend void swap(unordered_set& lhs, unordered_set& rhs) noexcept(noexcept(lhs.swap(rhs))) {
            lhs.swap(rhs);
        }

        // std::erase_if(set, pred): the predicate takes a const key & (C3)
        template <typename Pred>
        friend size_type erase_if(unordered_set& c, Pred pred) {
            return std::erase_if(c.set_, std::move(pred));
        }
    };

    // C6: the deduction guides of the forms with size_type / Hash / KeyEqual / Allocator. The constraints tell a
    // hash, an equality and an allocator apart.
    template <typename Key, typename Hash = std::hash<Key>, typename KeyEqual = std::equal_to<Key>,
              typename Allocator = std::allocator<Key>>
        requires std::invocable<const Hash&, const Key&>
              && std::invocable<const KeyEqual&, const Key&, const Key&>
              && requires { typename Allocator::value_type; }
    unordered_set(std::initializer_list<Key>, std::size_t = 0, Hash = Hash(), KeyEqual = KeyEqual(), Allocator = Allocator())
        -> unordered_set<Key, Hash, KeyEqual, Allocator>;

    template <typename Key, typename Allocator>
        requires requires { typename Allocator::value_type; }
    unordered_set(std::initializer_list<Key>, Allocator) -> unordered_set<Key, std::hash<Key>, std::equal_to<Key>, Allocator>;

    template <typename Key, typename Allocator>
        requires requires { typename Allocator::value_type; }
    unordered_set(std::initializer_list<Key>, std::size_t, Allocator)
        -> unordered_set<Key, std::hash<Key>, std::equal_to<Key>, Allocator>;

    template <typename Key, typename Hash, typename Allocator>
        requires std::invocable<const Hash&, const Key&>
              && requires { typename Allocator::value_type; }
    unordered_set(std::initializer_list<Key>, std::size_t, Hash, Allocator)
        -> unordered_set<Key, Hash, std::equal_to<Key>, Allocator>;

    template <typename InputIt, typename Key = typename std::iterator_traits<InputIt>::value_type,
              typename Hash = std::hash<Key>, typename KeyEqual = std::equal_to<Key>,
              typename Allocator = std::allocator<Key>>
        requires std::invocable<const Hash&, const Key&>
              && std::invocable<const KeyEqual&, const Key&, const Key&>
              && requires { typename Allocator::value_type; }
    unordered_set(InputIt, InputIt, std::size_t = 0, Hash = Hash(), KeyEqual = KeyEqual(), Allocator = Allocator())
        -> unordered_set<Key, Hash, KeyEqual, Allocator>;

    template <typename InputIt, typename Allocator,
              typename Key = typename std::iterator_traits<InputIt>::value_type>
        requires requires { typename Allocator::value_type; }
    unordered_set(InputIt, InputIt, std::size_t, Allocator)
        -> unordered_set<Key, std::hash<Key>, std::equal_to<Key>, Allocator>;

    template <typename InputIt, typename Hash, typename Allocator,
              typename Key = typename std::iterator_traits<InputIt>::value_type>
        requires std::invocable<const Hash&, const Key&>
              && requires { typename Allocator::value_type; }
    unordered_set(InputIt, InputIt, std::size_t, Hash, Allocator)
        -> unordered_set<Key, Hash, std::equal_to<Key>, Allocator>;

}

#endif //ASHPRENGER_UNORDERED_SET_HPP