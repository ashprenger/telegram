> **Component documentation.** File to take: `containers/ectovector.hpp`. Dependencies: the standard library only. Namespace: `ashprenger`.
> Index: [system.md](system.md).


# `ectovector<T>`

An abstract class that gives the whole `std::vector` interface (`at`, `[]`, `front`, `back`, iterators, `size`,
`push_back`, `insert`, `erase`, `resize`, `swap`, ...) on top of a vector that somebody else owns. A subclass
implements

```cpp
protected:
    virtual std::vector<T>* get_vector() const = 0;
```

and constructors/assignment itself. The members are forwarded as they are, so `get_vector()` must not throw: the
`noexcept` ones (`size()`, `begin()`) would terminate the program. (`json::value` does not use it any more for that
reason: it has its own array members that throw `error_type`.) `==` and `<=>` compare the elements (when `T` can be compared).

---

## Example

```cpp
#include <ashprenger/containers/ectovector.hpp>

class numbers : public ashprenger::ectovector<int> {
    std::vector<int>* storage_;                      // owned by somebody else
protected:
    std::vector<int>* get_vector() const override { return storage_; }
public:
    explicit numbers(std::vector<int>* storage) : storage_(storage) {}
};

std::vector<int> data {3, 1, 2};
numbers n(&data);
n.push_back(5);                 // data is {3, 1, 2, 5}
for (int x : n) { /* ... */ }
```

---

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
Author: Alexander Shprenger <alexander@shprenger.com>
License: MIT (see [LICENSE](../LICENSE)).
