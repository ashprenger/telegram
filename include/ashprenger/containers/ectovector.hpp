// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// ectovector<T>: a vector interface over std::vector storage owned by a subclass.

#ifndef ASHPRENGER_ECTO_VECTOR_HPP
#define ASHPRENGER_ECTO_VECTOR_HPP

#include <vector>
#include <algorithm>
#include <compare>
#include <concepts>
#include <initializer_list>
#include <utility>


namespace ashprenger {
    // Vector interface over storage owned by a subclass: get_vector() returns the underlying std::vector.
    // The class itself is abstract and holds no storage.
    template <typename T, typename Allocator = std::allocator<T>>
    class ectovector {
        using vector_t = std::vector<T, Allocator>;

    protected:
        virtual vector_t* get_vector() const = 0;

    public:
        virtual ~ectovector() = default;

        using value_type             = vector_t::value_type;
        using allocator_type         = vector_t::allocator_type;
        using size_type              = vector_t::size_type;
        using difference_type        = vector_t::difference_type;
        using reference              = vector_t::reference;
        using const_reference        = vector_t::const_reference;
        using pointer                = vector_t::pointer;
        using const_pointer          = vector_t::const_pointer;
        using iterator               = vector_t::iterator;
        using const_iterator         = vector_t::const_iterator;
        using reverse_iterator       = vector_t::reverse_iterator;
        using const_reverse_iterator = vector_t::const_reverse_iterator;


        /* -- has to be implemented in a subclass

        vector() noexcept(noexcept(Allocator())) = default;

        explicit vector(const Allocator& alloc) noexcept;
        explicit vector(size_type count, const T& value = T(), const Allocator& alloc = Allocator());

        template <typename InputIt>
        vector(InputIt first, InputIt last, const Allocator& alloc = Allocator());

        vector(std::initializer_list<T> init, const Allocator& alloc = Allocator());

        */

        reference at(size_type pos) { return get_vector()->at(pos); }
        const_reference at(size_type pos) const { return get_vector()->at(pos); }

        reference operator[](size_type pos) { return get_vector()->operator[](pos); }
        const_reference operator[](size_type pos) const { return get_vector()->operator[](pos); }

        reference front() { return get_vector()->front(); }
        const_reference front() const { return get_vector()->front(); }

        reference back() { return get_vector()->back(); }
        const_reference back() const { return get_vector()->back(); }

        T* data() noexcept { return get_vector()->data(); }
        const T* data() const noexcept { return get_vector()->data(); }

        iterator begin() noexcept { return get_vector()->begin(); }
        const_iterator begin() const noexcept { return get_vector()->begin(); }
        const_iterator cbegin() const noexcept { return get_vector()->cbegin(); }

        iterator end() noexcept { return get_vector()->end(); }
        const_iterator end() const noexcept { return get_vector()->end(); }
        const_iterator cend() const noexcept { return get_vector()->cend(); }

        reverse_iterator rbegin() noexcept { return get_vector()->rbegin(); }
        const_reverse_iterator rbegin() const noexcept { return get_vector()->rbegin(); }
        const_reverse_iterator crbegin() const noexcept { return get_vector()->crbegin(); }

        reverse_iterator rend() noexcept { return get_vector()->rend(); }
        const_reverse_iterator rend() const noexcept { return get_vector()->rend(); }
        const_reverse_iterator crend() const noexcept { return get_vector()->crend(); }

        [[nodiscard]] bool empty() const noexcept { return get_vector()->empty(); }
        size_type size() const noexcept { return get_vector()->size(); }
        size_type max_size() const noexcept { return get_vector()->max_size(); }
        void reserve(size_type new_cap) { get_vector()->reserve(new_cap); }
        size_type capacity() const noexcept { return get_vector()->capacity(); }
        void shrink_to_fit() { get_vector()->shrink_to_fit(); }


        void clear() noexcept { get_vector()->clear(); }

        iterator insert(const_iterator pos, const T& value) { return get_vector()->insert(pos, value); }
        iterator insert(const_iterator pos, T&& value) { return get_vector()->insert(pos, std::move(value)); }
        iterator insert(const_iterator pos, size_type count, const T& value) { return get_vector()->insert(pos, count, value); }
        template <typename InputIt>
        iterator insert(const_iterator pos, InputIt first, InputIt last) { return get_vector()->insert(pos, first, last); }
        iterator insert(const_iterator pos, std::initializer_list<T> i_list) { return get_vector()->insert(pos, i_list); }

        template <typename... Args>
        iterator emplace(const_iterator pos, Args&&... args) {
            return get_vector()->emplace(pos, std::forward<Args>(args)...);
        }

        iterator erase(const_iterator pos) { return get_vector()->erase(pos); }
        iterator erase(const_iterator first, const_iterator last) { return get_vector()->erase(first, last); }

        void push_back(const T& value) { get_vector()->push_back(value); }
        void push_back(T&& value) { get_vector()->push_back(std::move(value)); }

        template <typename... Args>
        reference emplace_back(Args&&... args) {
            return get_vector()->emplace_back(std::forward<Args>(args)...);
        }

        void pop_back() { get_vector()->pop_back(); }

        void resize(size_type count) { get_vector()->resize(count); }
        void resize(size_type count, const value_type& value) { get_vector()->resize(count, value); }

        void swap(ectovector& other) noexcept(noexcept(get_vector()->swap(*other.get_vector()))) {
            get_vector()->swap(*other.get_vector());
        }

        friend void swap(ectovector& lhs, ectovector& rhs) noexcept(noexcept(lhs.swap(rhs))) { lhs.swap(rhs); }

        allocator_type get_allocator() const noexcept { return get_vector()->get_allocator(); }

        // C4: assign, as in std::vector
        void assign(size_type count, const T& value) { get_vector()->assign(count, value); }

        template <typename InputIt>
        void assign(InputIt first, InputIt last) { get_vector()->assign(first, last); }

        void assign(std::initializer_list<T> i_list) { get_vector()->assign(i_list); }

        // std::erase_if(ectovector, pred)
        template <typename Pred>
        friend size_type erase_if(ectovector& container, Pred pred) {
            return std::erase_if(*container.get_vector(), std::move(pred));
        }

        // The elements are compared (the defaulted operators compared nothing: the class has no data of its own)
        bool operator==(const ectovector& other) const
            requires std::equality_comparable<T> {
            return *get_vector() == *other.get_vector();
        }
        auto operator<=>(const ectovector& other) const
            requires std::three_way_comparable<T> {
            return std::lexicographical_compare_three_way(get_vector()->begin(), get_vector()->end(),
                other.get_vector()->begin(), other.get_vector()->end());
        }
    };
}

#endif //ASHPRENGER_ECTO_VECTOR_HPP