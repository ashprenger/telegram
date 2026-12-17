// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// vector<T>: an inheritable wrapper of std::vector.

#ifndef ASHPRENGER_VECTOR_HPP
#define ASHPRENGER_VECTOR_HPP

#include <algorithm>
#include <concepts>
#include <vector>
#include <initializer_list>
#include <iterator>
#include <type_traits>
#include <utility>

namespace ashprenger {
    // Inheritable std::vector wrapper: the storage lives in the protected items_ member, so a subclass
    // can add behaviour while keeping the whole standard interface and the polymorphic destructor.
    template <typename T, typename Allocator = std::allocator<T>>
    class vector {
        using vector_t = std::vector<T, Allocator>;

    protected:
        vector_t items_;

    public:
        virtual ~vector() = default;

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

        // ---- constructors / assignment ----------------------------------------------------------------
        vector() noexcept(noexcept(Allocator())) = default;

        explicit vector(const Allocator& alloc) noexcept : items_(alloc) {}
        // C6: type_identity_t<T> keeps T out of the deduction of this constructor and the constructor out of the
        // implicit deduction guides; other types are converted to T (std::string from "x", double from int)
        explicit vector(size_type count, const std::type_identity_t<T>& value = T(), const Allocator& alloc = Allocator()) : items_(count, value, alloc) {}

        template <typename InputIt>
            requires std::input_iterator<InputIt>
        vector(InputIt first, InputIt last, const Allocator& alloc = Allocator()) : items_(first, last, alloc) {}

        vector(std::initializer_list<T> init, const Allocator& alloc = Allocator()) : items_(init, alloc) {}


        // ---- element access ---------------------------------------------------------------------------
        reference at(size_type pos) { return items_.at(pos); }
        const_reference at(size_type pos) const { return items_.at(pos); }

        reference operator[](size_type pos) { return items_[pos]; }
        const_reference operator[](size_type pos) const { return items_[pos]; }

        reference front() { return items_.front(); }
        const_reference front() const { return items_.front(); }

        reference back() { return items_.back(); }
        const_reference back() const { return items_.back(); }

        T* data() noexcept { return items_.data(); }
        const T* data() const noexcept { return items_.data(); }

        iterator begin() noexcept { return items_.begin(); }
        const_iterator begin() const noexcept { return items_.begin(); }
        const_iterator cbegin() const noexcept { return items_.cbegin(); }

        iterator end() noexcept { return items_.end(); }
        const_iterator end() const noexcept { return items_.end(); }
        const_iterator cend() const noexcept { return items_.cend(); }

        reverse_iterator rbegin() noexcept { return items_.rbegin(); }
        const_reverse_iterator rbegin() const noexcept { return items_.rbegin(); }
        const_reverse_iterator crbegin() const noexcept { return items_.crbegin(); }

        reverse_iterator rend() noexcept { return items_.rend(); }
        const_reverse_iterator rend() const noexcept { return items_.rend(); }
        const_reverse_iterator crend() const noexcept { return items_.crend(); }

        // ---- iterators and capacity -------------------------------------------------------------------
        [[nodiscard]] bool empty() const noexcept { return items_.empty(); }
        size_type size() const noexcept { return items_.size(); }
        size_type max_size() const noexcept { return items_.max_size(); }
        void reserve(size_type new_cap) { items_.reserve(new_cap); }
        size_type capacity() const noexcept { return items_.capacity(); }
        void shrink_to_fit() { items_.shrink_to_fit(); }


        // ---- modifiers --------------------------------------------------------------------------------
        void clear() noexcept { items_.clear(); }

        iterator insert(const_iterator pos, const T& value) { return items_.insert(pos, value); }
        iterator insert(const_iterator pos, T&& value) { return items_.insert(pos, std::move(value)); }
        iterator insert(const_iterator pos, size_type count, const T& value) { return items_.insert(pos, count, value); }
        template <typename InputIt>
        iterator insert(const_iterator pos, InputIt first, InputIt last) { return items_.insert(pos, first, last); }
        iterator insert(const_iterator pos, std::initializer_list<T> i_list) { return items_.insert(pos, i_list); }

        template <typename... Args>
        iterator emplace(const_iterator pos, Args&&... args) {
            return items_.emplace(pos, std::forward<Args>(args)...);
        }

        iterator erase(const_iterator pos) { return items_.erase(pos); }
        iterator erase(const_iterator first, const_iterator last) { return items_.erase(first, last); }

        void push_back(const T& value) { items_.push_back(value); }
        void push_back(T&& value) { items_.push_back(std::move(value)); }

        template <typename... Args>
        reference emplace_back(Args&&... args) {
            return items_.emplace_back(std::forward<Args>(args)...);
        }

        void pop_back() { items_.pop_back(); }

        void resize(size_type count) { items_.resize(count); }
        void resize(size_type count, const value_type& value) { items_.resize(count, value); }

        void swap(vector& other) noexcept(noexcept(items_.swap(other.items_))) {
            items_.swap(other.items_);
        }

        friend void swap(vector& lhs, vector& rhs) noexcept(noexcept(lhs.swap(rhs))) { lhs.swap(rhs); }

        allocator_type get_allocator() const noexcept { return items_.get_allocator(); }

        // assign (C3)
        void assign(size_type count, const T& value) { items_.assign(count, value); }

        template <typename InputIt>
        void assign(InputIt first, InputIt last) { items_.assign(first, last); }

        void assign(std::initializer_list<T> i_list) { items_.assign(i_list); }

        // std::erase_if(vector, pred) (C3)
        template <typename Pred>
        friend size_type erase_if(vector& container, Pred pred) { return std::erase_if(container.items_, std::move(pred)); }

        auto operator<=>(const vector&) const = default;
        bool operator==(const vector&) const = default;
    };

    template <typename T, typename Allocator>
    vector(std::initializer_list<T>, Allocator) -> vector<T, Allocator>;

    template <typename T>
    vector(std::initializer_list<T>) -> vector<T>;

    // C6: the forms with an allocator / count and value
    template <typename InputIt, typename Allocator = std::allocator<typename std::iterator_traits<InputIt>::value_type>>
        requires std::input_iterator<InputIt>
    vector(InputIt, InputIt) -> vector<typename std::iterator_traits<InputIt>::value_type, Allocator>;

    template <typename InputIt, typename Allocator>
        requires std::input_iterator<InputIt>
    vector(InputIt, InputIt, Allocator) -> vector<typename std::iterator_traits<InputIt>::value_type, Allocator>;

}
#endif //ASHPRENGER_VECTOR_HPP