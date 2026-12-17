<!-- Component: container wrappers. Files: include/ashprenger/containers/vector.hpp, unordered_map.hpp, unordered_set.hpp. -->
> **Component documentation.** Files to take: `containers/vector.hpp`, `containers/unordered_map.hpp`, `containers/unordered_set.hpp`, `containers/ectovector.hpp` (each one is independent).
> Dependencies: the standard library only. Namespace: `ashprenger`. Index: [system.md](system.md).

# How to use it in your project

Copy the files you need to your include folder and write `#include <ashprenger/containers/vector.hpp>` (or link the CMake target `ashprenger`). All container headers can be included at once with `#include <ashprenger/containers.hpp>`; it also includes `containers/timed.hpp` when the Boost.Asio headers are available (`__has_include(<boost/asio.hpp>)`).


# Container wrappers

`vector<T, Allocator>`, `unordered_map<K, V, ...>` and `unordered_set<T, ...>` wrap the standard container and keep it
in a **protected** member; `ectovector<T, Allocator>` is an interface over a `std::vector` that belongs to a subclass:

| Wrapper | Protected member | Underlying type |
|---|---|---|
| `vector` | `items_` | `std::vector<T, Allocator>` |
| `unordered_map` | `map_` | `std::unordered_map<...>`, `underlying()` returns it |
| `unordered_set` | `set_` | `std::unordered_set<...>`, `underlying()` returns it |
| `ectovector` | `get_vector()` (abstract) | `std::vector<T, Allocator>` returned by the subclass |

They have a virtual destructor and are meant to be **base classes**: a class "is a" container and adds its own
behaviour next to it. The IMAP objects use this (`class capability : public object, public vector<std::string>`).
Because they are polymorphic they are not drop-in replacements where the standard container is passed by
reference to templates that require the exact type.

## What is supported

Everything the standard container has, except the few things below (the standard names are kept, so the code of a
`std::` container works after changing the type).

| Operation | `vector` | `unordered_map` | `unordered_set` | `ectovector` |
|---|---|---|---|---|
| constructors, assignment, `swap` (+ `std::swap`/free `swap`) | yes | yes | yes | `swap` / free `swap` only (constructors belong to the subclass) |
| `begin/end`, `cbegin/cend`, `rbegin/rend` | yes | yes | yes | yes |
| `size`, `max_size`, `empty`, `get_allocator` | yes | yes | yes | yes |
| capacity: `reserve`, `capacity`, `shrink_to_fit` | yes | `reserve`, `rehash`, `load_factor` | same | as `vector` |
| modifiers: `insert`, `emplace`, `erase`, `clear`, `assign` | yes | `insert`, `insert_or_assign`, `emplace`, `try_emplace`, `erase`, `extract`, `merge`, `clear` | `insert`, `emplace`, `erase`, `extract`, `merge`, `clear` | `assign(count, value)`, `assign(first, last)`, `assign({...})` |
| lookup: `at`, `[]`, `find`, `count`, `contains`, `equal_range` | `at`, `[]`, `data`, `front`, `back` | yes | yes | as `vector` |
| `std::erase_if(container, pred)` | yes | yes | yes (the predicate sees the key) | yes (free friend) |
| deduction guides (`vector v{1, 2}`, `unordered_set s{std::string("a")}`) | yes | yes, also from a pair of iterators | yes | no (the constructors are defined by the subclass) |
| heterogeneous lookup by another key (`string_view`) | - | with a transparent hash | with a transparent hash | - |
| heterogeneous `erase` / `extract` by another key | - | with a transparent hash (when `K` is not an iterator) | same | - |

The last row is the point of `object`: its hash is `json::string_hash` (transparent), so `find(std::string_view)` and
`contains(std::string_view)` build no `std::string`. A wrapper with the default `std::hash` keeps the standard
behaviour: only its own key type, and a call with another one is a compile error with a readable message (the
`transparent_lookup` concept, not a template error inside the standard library).

`merge` between two specializations of one wrapper (a different hash) is supported: the nodes are moved through
`underlying()` (a protected member of another specialization is not reachable, C1).

## Deduction guides (C6)

| Call | Deduced type |
|---|---|
| `vector v{1, 2}` | `vector<int>` |
| `vector v{1, 2}, alloc` | `vector<int, Allocator>` |
| `vector v(first, last)` | `vector<value_type, std::allocator<value_type>>` |
| `vector v(first, last, alloc)` | `vector<value_type, Allocator>` |
| `unordered_set s{std::string("a")}`, plus `(init, size_type[, hash[, equal[, alloc]]])` and `(init, alloc)` | `unordered_set<Key, Hash, KeyEqual, Allocator>` |
| `unordered_set s(first, last)` / `(first, last, size_type, hash, equal, alloc)` | as above, the omitted hash/equal/allocator are the defaults |
| `unordered_map m{std::pair{"k", 1}}`, plus `(init, size_type[, hash[, equal[, alloc]]])` and `(init, size_type, alloc)` | `unordered_map<Key, V, Hash, KeyEqual, Allocator>` |
| `unordered_map m(first, last)` / `(first, last, size_type, hash, equal, alloc)` | as above, `first`/`second` of the pair give `Key`/`V` |

A guide deduces only the types that are present in the call: the forms with a bucket count and a hash function take
all of `Hash`, `KeyEqual`, `Allocator` only through the corresponding arguments (the defaults are the usual
`std::hash`, `std::equal_to` and `std::allocator`). The count/value form of `vector` has no guide (as in the standard
library), and `ectovector` cannot have guides because its subclass defines the constructors; write `vector<T>` or
`unordered_map<K, V>` explicitly for these forms.

## Missing, and why

| Not there | Standard equivalent |
|---|---|
| `std::erase(vector, value)` for a wrapper (only the unqualified `erase_if`) | `std::erase` is overloaded for `std::vector` only, ADL cannot find it for a wrapper |
| deduction guides for `ectovector` | the constructors are defined by the subclass, not by `ectovector` |
| `vector(count, value)` deduction | no standard guide either; write `vector<std::string> v(3, "x")` |
| heterogeneous `erase`/`extract` without a transparent hash | compile error via the `transparent_lookup` concept |

## Example

```cpp
#include <ashprenger/containers/vector.hpp>

// a class that IS a vector of names and has its own behaviour
class playlist : public ashprenger::vector<std::string> {
public:
    using vector::vector;                     // the constructors are not inherited by themselves
    std::string longest() const {
        std::string best;
        for (const auto& name : items_) if (name.size() > best.size()) best = name;
        return best;
    }
};

playlist p {"a", "bb", "ccc"};
p.push_back("dddd");           // the whole std::vector interface
p.longest();                   // "dddd"
```

The same pattern works with `unordered_map<K, V>` (member `map_`, `underlying()`) and `unordered_set<T>` (member `set_`,
`underlying()`).

## Tests

`tests/containers_test.cpp` (CTest `containers_unit`): the standard interface, the merge between specializations, the
transparent lookup, `erase_if`, `assign`, `swap`, heterogeneous `erase`/`extract`, `ectovector`'s `assign` /
`get_allocator` / `erase_if` and the deduction guides (with `static_assert`s on the deduced types).

---

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
Author: Alexander Shprenger <alexander@shprenger.com>
License: MIT (see [LICENSE](../LICENSE)).
