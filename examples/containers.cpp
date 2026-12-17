// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// The containers: they are base classes for your own types, not replacements of the std:: ones.
// Links a single target: ashprenger::containers (the standard library is all it needs).

#include <ashprenger/containers/ectovector.hpp>
#include <ashprenger/containers/unordered_set.hpp>
#include <ashprenger/containers/vector.hpp>

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

namespace {
    // "is a" list of names that has its own behaviour: the IMAP objects are built the same way
    class playlist : public ashprenger::vector<std::string> {
    public:
        using vector::vector;               // the constructors are not inherited by themselves

        [[nodiscard]] std::string longest() const {
            std::string best;
            for (const auto& name : items_) if (name.size() > best.size()) best = name;
            return best;
        }
    };

    // "has a" vector of numbers: the storage belongs to the object, the std::vector interface comes from ectovector
    class numbers : public ashprenger::ectovector<int> {
    protected:
        std::vector<int>* get_vector() const override { return storage_; }
    public:
        explicit numbers(std::vector<int>* storage) : storage_(storage) {}
    private:
        std::vector<int>* storage_;
    };
}

int main() {
    playlist names {"jazz", "blues", "rock and roll"};
    names.push_back("classical");           // the whole std::vector interface
    std::cout << names.size() << " tracks, the longest: " << names.longest() << '\n';

    // A set: the flags of a message, each one is stored only once
    ashprenger::unordered_set<std::string> flags {"\\Seen", "\\Flagged"};
    flags.insert("\\Seen");                 // the second time nothing changes
    std::cout << flags.size() << " flags, \\Seen: " << flags.contains("\\Seen") << '\n';

    // ectovector: push_back() writes into the vector of somebody else
    std::vector<int> storage {3, 1, 2};
    numbers ordered(&storage);
    ordered.push_back(5);
    std::ranges::sort(ordered);
    for (const int value : ordered) std::cout << value << ' ';
    std::cout << "\nstorage is sorted by the same iterators: " << std::boolalpha << std::ranges::is_sorted(storage) << '\n';

    return 0;
}