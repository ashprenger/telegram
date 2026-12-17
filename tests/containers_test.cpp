// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// The tests of the container wrappers: the interface of the standard container, the transparent lookup, the merge
// between specializations and the deduction guides (to-do C1, C2, C3). Without network, without a test framework.

#include <ashprenger/containers.hpp>

#include <algorithm>
#include <concepts>
#include <functional>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
    using namespace ashprenger;
    int failures = 0;

    void check(const bool condition, const std::string& name) {
        if (!condition) {
            ++failures;
            std::cout << "FAIL  " << name << std::endl;
        }
    }

    // The hash of a text that lets a std::string_view be looked up in a map of std::string (C2)
    struct text_hash {
        using is_transparent = void;
        std::size_t operator()(const std::string_view text) const noexcept { return std::hash<std::string_view> {}(text); }
    };

    using named_map = unordered_map<std::string, int, text_hash, std::equal_to<>>;

    void map_tests() {
        // C1: merge between two specializations of the wrapper (a different hash) compiles and merges
        named_map target;
        target["a"] = 1;
        target["b"] = 2;
        unordered_map<std::string, int> source;
        source["b"] = 20;       // the key is in both: the target keeps its member
        source["c"] = 30;
        target.merge(source);
        check(target.size() == 3 && target.at("b") == 2 && target.at("c") == 30, "merge of another hash");
        check(source.size() == 1 && source.at("b") == 20, "merge takes the nodes out of the source");

        // The other direction too
        unordered_map<std::string, int> reverse;
        reverse["z"] = 26;
        reverse.merge(target);
        check(reverse.size() == 4 && reverse.at("a") == 1, "merge into the other hash");

        // C2: no std::string is built for a lookup by string_view
        named_map by_name;
        by_name["one"] = 1;
        by_name["two"] = 2;
        const std::string_view one = "one";
        check(by_name.find(one) != by_name.end() && by_name.find(one)->second == 1, "find by string_view");
        check(by_name.contains(one) && by_name.count(one) == 1, "contains and count by string_view");
        const char* one_ptr = "one";
        check(by_name.find(one_ptr) != by_name.end() && by_name.contains(one_ptr) && by_name.count(one_ptr) == 1,
            "find, contains and count by const char*");
        check(!by_name.contains(std::string_view("three")), "a missing key by string_view");
        const auto& constant = by_name;
        check(constant.find(one) != constant.end(), "find by string_view on a const map");
        check(by_name.equal_range(one).first != by_name.equal_range(one).second
                && by_name.equal_range(one).first->second == 1, "equal_range by string_view");
        check(constant.equal_range(one).first != constant.equal_range(one).second
                && constant.equal_range(one).first == by_name.find(one), "equal_range by string_view on a const map");

        // The map with a non-transparent hash keeps working with its own key
        unordered_map<std::string, int> plain;
        plain["x"] = 7;
        check(plain.find(std::string("x")) != plain.end() && plain.contains("x"), "a lookup by the key itself");

        // C3: erase_if with a predicate
        unordered_map<std::string, int> numbers{{"a", 1}, {"b", 2}, {"c", 3}};
        const auto removed = erase_if(numbers, [](const auto& member) { return member.second < 3; });
        check(removed == 2 && numbers.size() == 1 && numbers.contains("c"), "std::erase_if of a map");

        // The interface the standard map has
        check(numbers.underlying().size() == numbers.size(), "underlying()");
        named_map swapped;
        swapped["q"] = 9;
        swap(swapped, by_name);
        check(swapped.size() == 2 && by_name.size() == 1 && by_name.at("q") == 9, "swap of two maps");
        check(by_name.get_allocator() == std::allocator<std::pair<const std::string, int>> {}, "get_allocator()");

        // The deduction guides
        ashprenger::unordered_map from_list{std::pair {std::string("k"), 1}};
        static_assert(std::same_as<decltype(from_list), ashprenger::unordered_map<std::string, int>>);
        check(from_list.at("k") == 1, "deduction from an initializer list");

        const std::vector<std::pair<std::string, int>> pairs{{"p", 1}, {"q", 2}};
        ashprenger::unordered_map from_pairs(pairs.begin(), pairs.end());
        static_assert(std::same_as<decltype(from_pairs), ashprenger::unordered_map<std::string, int>>);
        check(from_pairs.size() == 2, "deduction from a pair of iterators");
    }

    void set_tests() {
        // C3: erase_if takes a predicate (not a KeyEqual)
        unordered_set<int> numbers{1, 2, 3, 4};
        const auto removed = erase_if(numbers, [](const int number) { return number % 2 == 1; });
        check(removed == 2 && numbers.size() == 2 && numbers.contains(4), "std::erase_if of a set");

        // C2: the lookup by string_view where the hash is transparent
        unordered_set<std::string, text_hash, std::equal_to<>> names{"anna", "boris"};
        const std::string_view anna = "anna";
        check(names.contains(anna) && names.find(anna) != names.end() && names.count(anna) == 1, "a set by string_view");
        const char* anna_ptr = "anna";
        check(names.contains(anna_ptr) && names.find(anna_ptr) != names.end() && names.count(anna_ptr) == 1,
            "a set by const char*");
        check(names.equal_range(anna).first != names.equal_range(anna).second
                && *names.equal_range(anna).first == "anna", "a set equal_range by string_view");
        const auto& constant_names = names;
        check(constant_names.equal_range(anna).first != constant_names.equal_range(anna).second,
            "a const set equal_range by string_view");

        // A set still finds by its own key
        unordered_set<std::string> plain{"x"};
        check(plain.contains("x") && plain.find(std::string("x")) != plain.end(), "a lookup by the key itself");

        // The deduction guides
        ashprenger::unordered_set deduced{std::string("a"), std::string("b")};
        static_assert(std::same_as<decltype(deduced), ashprenger::unordered_set<std::string>>);
        check(deduced.size() == 2, "deduction of a set");

        const std::vector<int> source{1, 2, 2};
        ashprenger::unordered_set from_iterators(source.begin(), source.end());
        static_assert(std::same_as<decltype(from_iterators), ashprenger::unordered_set<int>>);
        check(from_iterators.size() == 2, "deduction of a set from iterators");
    }

    void vector_tests() {
        // C3: assign, get_allocator, erase_if, swap
        vector<int> numbers{1, 2, 3, 4};
        numbers.assign(2, 7);
        check(numbers.size() == 2 && numbers[0] == 7 && numbers[1] == 7, "assign by a count");

        numbers.assign({5, 6, 7});
        check(numbers.size() == 3 && numbers.back() == 7, "assign from a list");

        const std::vector<int> source{8, 9};
        numbers.assign(source.begin(), source.end());
        check(numbers.size() == 2 && numbers.front() == 8, "assign from iterators");

        const auto removed = erase_if(numbers, [](const int number) { return number > 8; });
        check(removed == 1 && numbers.size() == 1 && numbers[0] == 8, "std::erase_if of a vector");

        check(numbers.get_allocator() == std::allocator<int> {}, "get_allocator() of a vector");

        vector<int> other{1};
        swap(numbers, other);
        check(numbers[0] == 1 && other[0] == 8, "swap of two vectors");

        // The count/value constructor converts the value to T
        ashprenger::vector<int> counted(3, 4);
        check(counted.size() == 3 && counted[0] == 4 && counted[2] == 4, "count/value constructor");
        ashprenger::vector<double> converted(2, 1);
        check(converted.size() == 2 && converted[1] == 1.0, "count/value constructor converts the type");
        ashprenger::vector<std::string> words(2, "x");
        check(words.size() == 2 && words[1] == "x", "count/value constructor with a string literal");

        // The deduction guides
        ashprenger::vector deduced{1, 2, 3};
        static_assert(std::same_as<decltype(deduced), ashprenger::vector<int>>);
        check(deduced.size() == 3, "deduction of a vector");

        ashprenger::vector from_iterators(source.begin(), source.end());
        static_assert(std::same_as<decltype(from_iterators), ashprenger::vector<int>>);
        check(from_iterators.size() == 2, "deduction of a vector from iterators");
    }


    // C4: the methods that C3 added to vector, now in the interface over the storage of a subclass
    struct int_vector : ectovector<int> {
        std::vector<int> storage;
        std::vector<int>* get_vector() const override { return const_cast<std::vector<int>*>(&storage); }
    };

    void ectovector_tests() {
        int_vector a;
        a.assign(3, 7);
        check(a.size() == 3 && a[0] == 7 && a.back() == 7, "ectovector: assign by a count");
        a.assign({1, 2, 3, 4});
        check(a.size() == 4 && a[2] == 3, "ectovector: assign from a list");
        const std::vector<int> source{8, 9};
        a.assign(source.begin(), source.end());
        check(a.size() == 2 && a.front() == 8, "ectovector: assign from iterators");
        check(a.get_allocator() == std::allocator<int> {}, "ectovector: get_allocator");
        const auto removed = erase_if(a, [](const int number) { return number > 8; });
        check(removed == 1 && a.size() == 1 && a[0] == 8, "ectovector: erase_if");
        int_vector b;
        b.assign(1, 5);
        swap(a, b);
        check(a[0] == 5 && b[0] == 8, "ectovector: free swap");
    }

    // C5: heterogeneous erase and extract
    void heterogeneous_erase_tests() {
        named_map map;
        map["one"] = 1;
        map["two"] = 2;
        check(map.erase(std::string_view("one")) == 1 && !map.contains(std::string_view("one")), "C5: erase by string_view");
        check(map.erase(std::string_view("none")) == 0, "C5: erase of a missing key");
        auto node = map.extract(std::string_view("two"));
        check(node.key() == "two" && map.empty(), "C5: extract by string_view");
        auto missing = map.extract(std::string_view("two"));
        check(missing.empty(), "C5: extract of a missing key");

        unordered_set<std::string, text_hash, std::equal_to<>> set{"a", "b"};
        check(set.erase(std::string_view("a")) == 1 && set.size() == 1, "C5: set erase by string_view");
        auto set_node = set.extract(std::string_view("b"));
        check(set_node.value() == "b" && set.empty(), "C5: set extract by string_view");
    }

    // C6: the deduction guides with size_type / Hash / KeyEqual / Allocator
    void deduction_guide_tests() {
        const std::vector<std::pair<std::string, int>> pairs{{"p", 1}, {"q", 2}};
        const auto map = ashprenger::unordered_map(pairs.begin(), pairs.end(), 8u, text_hash {}, std::equal_to<> {});
        static_assert(std::same_as<std::remove_const_t<decltype(map)>,
            unordered_map<std::string, int, text_hash, std::equal_to<>>>);
        check(map.size() == 2 && map.at("q") == 2, "C6: map guide with size, hash and equal");

        const std::vector<std::string> words{"a", "b"};
        const auto set = ashprenger::unordered_set(words.begin(), words.end(), 8u, text_hash {}, std::equal_to<> {});
        static_assert(std::same_as<std::remove_const_t<decltype(set)>,
            unordered_set<std::string, text_hash, std::equal_to<>>>);
        check(set.size() == 2, "C6: set guide with size, hash and equal");

        const auto from_range = ashprenger::vector(pairs.begin(), pairs.end(), std::allocator<std::pair<std::string, int>> {});
        static_assert(std::same_as<std::remove_const_t<decltype(from_range)>,
            ashprenger::vector<std::pair<std::string, int>>>);
        check(from_range.size() == 2, "C6: vector guide with an allocator");

        using map_alloc = std::allocator<std::pair<const std::string, int>>;
        using map_init = std::initializer_list<std::pair<const std::string, int>>;
        const map_init init_pairs{{"a", 1}, {"b", 2}};
        const auto map_by_alloc = ashprenger::unordered_map(init_pairs, 8u, map_alloc {});
        static_assert(std::same_as<std::remove_const_t<decltype(map_by_alloc)>,
            unordered_map<std::string, int, std::hash<std::string>, std::equal_to<std::string>, map_alloc>>);
        const auto map_by_hash = ashprenger::unordered_map(init_pairs, 8u, text_hash {});
        static_assert(std::same_as<std::remove_const_t<decltype(map_by_hash)>,
            unordered_map<std::string, int, text_hash>>);
        const auto map_by_hash_alloc = ashprenger::unordered_map(init_pairs, 8u, text_hash {}, map_alloc {});
        static_assert(std::same_as<std::remove_const_t<decltype(map_by_hash_alloc)>,
            unordered_map<std::string, int, text_hash, std::equal_to<std::string>, map_alloc>>);
        check(map_by_alloc.size() == 2 && map_by_hash.size() == 2 && map_by_hash_alloc.size() == 2,
            "C6: map guides with an initializer list, allocator and hash");

        using set_alloc = std::allocator<std::string>;
        const std::initializer_list<std::string> init_words{"a", "b"};
        const auto set_by_alloc = ashprenger::unordered_set(init_words, 8u, set_alloc {});
        static_assert(std::same_as<std::remove_const_t<decltype(set_by_alloc)>,
            unordered_set<std::string, std::hash<std::string>, std::equal_to<std::string>, set_alloc>>);
        const auto set_by_hash = ashprenger::unordered_set(init_words, 8u, text_hash {});
        static_assert(std::same_as<std::remove_const_t<decltype(set_by_hash)>,
            unordered_set<std::string, text_hash>>);
        const auto set_by_hash_alloc = ashprenger::unordered_set(init_words, 8u, text_hash {}, set_alloc {});
        static_assert(std::same_as<std::remove_const_t<decltype(set_by_hash_alloc)>,
            unordered_set<std::string, text_hash, std::equal_to<std::string>, set_alloc>>);
        check(set_by_alloc.size() == 2 && set_by_hash.size() == 2 && set_by_hash_alloc.size() == 2,
            "C6: set guides with an initializer list, allocator and hash");

        const auto map_pairs_alloc = ashprenger::unordered_map(pairs.begin(), pairs.end(), 8u, map_alloc {});
        static_assert(std::same_as<std::remove_const_t<decltype(map_pairs_alloc)>,
            unordered_map<std::string, int, std::hash<std::string>, std::equal_to<std::string>, map_alloc>>);
        const auto set_words_alloc = ashprenger::unordered_set(words.begin(), words.end(), 8u, set_alloc {});
        static_assert(std::same_as<std::remove_const_t<decltype(set_words_alloc)>,
            unordered_set<std::string, std::hash<std::string>, std::equal_to<std::string>, set_alloc>>);
        check(map_pairs_alloc.size() == 2 && set_words_alloc.size() == 2,
            "C6: iterator guides with an allocator");
    }
}

int main() {
    map_tests();
    set_tests();
    vector_tests();
    ectovector_tests();
    heterogeneous_erase_tests();
    deduction_guide_tests();
    std::cout << (failures == 0 ? "Containers: all the unit tests have passed" : "Containers: some unit tests have failed")
        << std::endl;
    return failures == 0 ? 0 : 1;
}