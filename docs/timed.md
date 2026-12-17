> **Component documentation.** File to take: `containers/timed.hpp`. Dependencies: Boost.Asio (header-only part is enough), the standard library.
> Namespace: `ashprenger`. CMake: `target_link_libraries(app PRIVATE Boost::headers)`. Index: [system.md](system.md).


# Timed objects and containers (`containers/timed.hpp`)

Objects that live in containers for a limited time and remove themselves when the time is over. Used by the IMAP
client for commands that wait for an answer (time-out).

## `timed_object`

Base class (`enable_shared_from_this`). Construct with an `io_context&` or an `asio::any_io_executor` (a `strand` too).

| Member | Meaning |
|---|---|
| `start_timer(duration)` | Extends the life time: the object lives until the **maximum** of all deadlines given to it (T6). |
| `stop_timer()` | Cancels the own deadline and every container deadline of the object. |
| `destroy()` | Removes the object from all its containers now (`on_erase()` is called). |
| `virtual on_timeout()` | The time is over; the object is then removed from all containers. |
| `virtual on_erase()` | `destroy()` or `erase` was called. |
| `virtual on_clear()` | The container was cleared (`clear()`); the object stays alive, only detached from it. |
| `virtual on_detach(container_id)` | The object was detached from one container (by `clear()` or by an erase of that container) and is still bound to another / alive. |
| `static set_exception_handler(fn)` | Where an exception that leaves a hook goes; the default prints it to `stderr` and the event loop keeps running (T5). |
| `static exception_handler()` | The current handler. |

### Event -> hook table (T6)

| Event | Hooks, in this order |
|---|---|
| deadline reached | `on_timeout()`, then the object is removed from every container (the erase does not call `on_erase()`) |
| `destroy()` | `on_erase()`, then the object is removed from every container |
| `container.erase(key / ptr / erase_at)` | `on_erase()`, then the object is removed from the other containers |
| `container.clear()` | `on_clear()`, then `on_detach(container_id)` for each container cleared; the object stays alive and keeps its other bindings |
| detach from one container while the object stays bound to another | `on_detach(container_id)` (and `on_clear()` if that container was cleared) |

Every hook call is wrapped in a `try`/`catch`; an exception goes to `exception_handler()` and never escapes into
`io_context::run()`. The lifetime rule is "the object lives until the **maximum** of all lifetimes given to it":
`start_timer()` and an attach with a lifetime only extend the current deadline, and `stop_timer()` cancels all of them.
All of this runs on the executor of the object's timer; the object puts its own strand on top of the given executor, so
the executor may be a multi-threaded pool. An object created by a container uses the container's strand.

## `timed_container<Container, timer_mode Mode>`

A wrapper over `std::vector/list/deque`, `std::map/unordered_map` or `std::set/unordered_set` of
`std::shared_ptr<T>` where `T : timed_object`. The kind of container is detected by concepts
(`sequence_container`, `rnd_access_container`, `map_container`, `set_container`).

The container is constructed from an `io_context&` or an `asio::any_io_executor` (T4), so it can live on a strand of
a `thread_pool` or on a shared executor; internally it owns an `asio::strand<asio::any_io_executor>`, and the objects
created by it always get the executor of that container. There are **no** `begin()`/`end()` and no iterator typedefs:
an element lives on the strand of the container, so an iterator handed out would be a race (T9).

`timer_mode::per_object` is the default: every object owns an `asio::steady_timer` (simple and exact). With
`timer_mode::per_container` the container keeps one `asio::steady_timer` and a `multimap<deadline, weak_ptr>` queue
(T7) and arms the timer to the earliest deadline; the object's own timer functions are not used for these bindings.

```cpp
timed_container<std::unordered_map<uint16_t, std::shared_ptr<command>>> waiting(io);
waiting.emplace(token, cmd, 10s);                             // insert, remove after 10 s
waiting.async_with_lock([](const auto& map) { /* read only */ });
waiting.size([](std::size_t n) { std::cout << n << '\n'; });   // async read
waiting.find(key, [](std::shared_ptr<command> c) { /* or empty */ });
waiting.contains(key, [](bool found) { /* ... */ });
```

| Containers | Operations |
|---|---|
| sequence | `emplace_back(lifetime, args...)`, `emplace_back(args...)`, `push_back(ptr, lifetime)`, `emplace_back(ptr, lifetime)`, `erase(ptr)`, `erase_at(i)` (random access) |
| map | `emplace(key, lifetime, args...)`, `emplace(key, lifetime, cb, args...)` (the callback gets `(weak_ptr, inserted)`), `emplace(key, ptr, lifetime)`, `insert_or_assign(key, lifetime, args...)`, `erase(key)` |
| set | `emplace(lifetime, args...)`, `emplace(ptr, lifetime)`, `erase(ptr)` |
| all | `clear()`, `async_with_lock(fn)` (`fn(const Container&)`), `with_lock(fn)` (legacy, `fn(Container&)`), `size(cb)`, `contains(key, cb)`, `find(key, cb)`, `for_each(fn)` |

`emplace(key, ...)` on a map leaves the existing object in place when the key is already there; the returned
`weak_ptr` may already be expired and the optional callback says `inserted = false` (T1). `insert_or_assign` puts the
new object under the key and then destroys the old one (`on_erase()` is called); erasing by a key/pointer removes only
the expected object (the binding checks the object identity under the container's strand).

**Concurrency model.** The container is guarded by a strand: every operation is *posted* to it. Consequences:

* Operations are **asynchronous** - after `emplace` returns the element is not yet in the container. Operations
  posted from one thread run in the order they were posted, and any read posted later sees the result of all earlier
  ones.
* To read, use `async_with_lock(fn)` (the result is an argument of the callback, so the reference cannot dangle) or
  `size`, `contains`, `find`, `for_each`. `with_lock(fn)` is kept only for the transition: it gives a mutable
  reference to the container on the strand, so `fn` must not keep it after returning and the reference may die before
  `fn` runs if the caller's lifetime is shorter.
* The state of a container is shared with queued handlers, so it is safe to destroy the container while handlers are
  still queued. Objects refer to the container weakly.
* Every container has a process-wide unique id; an object may be in several containers (of different types) at once.
* The lifetime may be given per insertion; `std::nullopt` means "until erased".

---

## Example

```cpp
#include <ashprenger/containers/timed.hpp>
using namespace ashprenger;

struct request : timed_object {
    explicit request(asio::io_context& io) : timed_object(io) {}
    void on_timeout() override { std::cout << "no answer\n"; }
};

asio::io_context io;
timed_container<std::unordered_map<int, std::shared_ptr<request>>> waiting(io);
waiting.emplace<request>(1, 5s);                       // key 1, removed after 5 seconds, on_timeout() is called
waiting.erase(1);                                      // remove it earlier (on_erase() is called)
waiting.async_with_lock([](const auto& map) {          // read on the strand, the result in the callback
    std::cout << map.size() << '\n';
});
io.run();
```

---

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
Author: Alexander Shprenger <alexander@shprenger.com>
License: MIT (see [LICENSE](../LICENSE)).
