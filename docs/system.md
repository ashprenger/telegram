# System library (`ashprenger`)

A small header-only C++20 library with the building blocks used by the mail client: container wrappers, a JSON
implementation, timed containers and an asynchronous TCP/TLS stream. Everything lives in the namespace
`ashprenger` (JSON in `ashprenger::json`, the stream in `ashprenger::streams`).

* Language level: C++20 only (concepts, `<=>`, `std::erase_if`).
* Dependencies: the standard library; `containers/timed.hpp` needs Boost.Asio (headers only), `streams/` needs Boost.Asio and
  OpenSSL. Every component is a CMake target of its own, so a user links only what it needs.
* Installation: `cmake --install <build> --prefix <where>`; then `find_package(ashprenger COMPONENTS ...)` gives the
  same targets, and the dependencies of the requested components are found by the package itself.
* License: MIT (`LICENSE`).

## Components (each one has its own document)

```
include/ashprenger/
  version.hpp          ASHPRENGER_VERSION, ashprenger::version
  containers.hpp       includes all the containers (and timed.hpp when Boost.Asio headers are available)
  containers/vector.hpp          vector<T>               - inheritable wrapper of std::vector
  containers/unordered_map.hpp   unordered_map<K, V>     - inheritable wrapper of std::unordered_map
  containers/unordered_set.hpp   unordered_set<T>        - inheritable wrapper of std::unordered_set
  containers/ectovector.hpp      ectovector<T>           - vector interface over storage owned by a subclass
  containers/timed.hpp           timed_object, timed_container<C>
  json/                json::object, json::value, json::parse, json errors, SAX parser
  streams.hpp           includes streams/tcp_stream.hpp and streams/proxy.hpp
  streams/tcp_stream.hpp  streams::tcp_stream
  streams/tls.hpp         streams::tls_options, tls_mode, tls_errc, certificate_info
  streams/proxy.hpp       streams::proxy_options, streams::async_connect_proxy (SOCKS5, HTTP CONNECT)
```

The version is visible to the program as well: `#include <ashprenger/version.hpp>` gives
`ASHPRENGER_VERSION_MAJOR/MINOR/PATCH`, `ASHPRENGER_VERSION` (`"0.1.0"`) and `ashprenger::version`. The same value
is in `project(... VERSION)` and the package config, so a bug report can name it. Log it together with the version
of the program when a connection fails, or print it in `--version`.

CMake targets, one per component: `ashprenger::containers` (standard library only), `ashprenger::json` (links
`ashprenger::containers`), `ashprenger::timed` (Boost.Asio), `ashprenger::streams` (Boost.Asio, OpenSSL and the
certificate store of the system) and `ashprenger::telegram` (links `ashprenger::json` and `ashprenger::streams`; Bot API
client, update dispatcher, webhook/Mini App HTTP server and initData validation). `ashprenger::ashprenger` remains as an old name of `ashprenger::containers`.

```cmake
# inside this repository: the examples link exactly what a user of the installed package links
add_subdirectory(../system system_build)
target_link_libraries(app PRIVATE ashprenger::json)

# a program of its own, with the library installed
find_package(ashprenger 0.1 CONFIG REQUIRED COMPONENTS json timed)
target_link_libraries(app PRIVATE ashprenger::json ashprenger::timed)
```

A component is found only when it is a part of the installed package, so `find_package(ashprenger COMPONENTS streams)`
with `-DASHPRENGER_BUILD_STREAMS=OFF` is an error instead of a target that does not exist. The dependencies are looked
up for the requested components only: a JSON-only user needs neither Boost nor OpenSSL, and the package does not call
`find_package(Boost)` for it.

If `COMPONENTS` is **omitted**, the package looks up the dependencies of every installed component, because the program
may link any of them: on an installation with `timed` or `streams`, `find_package(ashprenger)` then asks for Boost (and
OpenSSL for `streams`). This is the old behaviour kept for compatibility; a JSON-only program should always write
`find_package(ashprenger 0.1 CONFIG REQUIRED COMPONENTS json)`. The imported targets use `Boost::headers` (the modern
name of the header-only Boost interface target) rather than the deprecated `Boost::boost`.

Build options of the library itself:

| Option | Default | Meaning |
|---|---|---|
| `ASHPRENGER_BUILD_TIMED` | `ON` | Build `ashprenger::timed` (needs Boost.Asio) |
| `ASHPRENGER_BUILD_STREAMS` | `ON` | Build `ashprenger::streams` (needs Boost.Asio and OpenSSL) |
| `ASHPRENGER_BUILD_TELEGRAM` | `ON` | Build `ashprenger::telegram` (skipped when `ASHPRENGER_BUILD_STREAMS` is `OFF`) |
| `ASHPRENGER_BUILD_TESTS` | `ON` at the top level | Build and register the tests with CTest: `json_unit`, `json_corpus`, `containers_unit`, `timed_unit`, `streams_local`, `telegram_unit`, `telegram_extras_unit` and the `example_telegram_*_demo` example tests |
| `ASHPRENGER_BUILD_EXAMPLES` | `ON` at the top level | Build `example_<component>` for every built component |
| `ASHPRENGER_BUILD_FUZZERS` | `OFF` | With Clang, build `json_fuzz` (libFuzzer over `parse_value` with `parse_options::untrusted()`) |

```sh
cmake -S . -B build -DASHPRENGER_BUILD_TIMED=OFF -DASHPRENGER_BUILD_STREAMS=OFF  # a JSON-only library
cmake --build build -j
cmake --install build --prefix ~/.local
```

---

| Component | Files | Document | Target | Needs |
|---|---|---|---|---|
| Container wrappers `vector`, `unordered_map`, `unordered_set` | `containers/vector.hpp`, `containers/unordered_map.hpp`, `containers/unordered_set.hpp` | [containers.md](containers.md) | `ashprenger::containers` | - |
| `ectovector` | `containers/ectovector.hpp` | [ectovector.md](ectovector.md) | `ashprenger::containers` | - |
| JSON | `json/*.hpp` | [json.md](json.md) | `ashprenger::json` | `containers/unordered_map.hpp` |
| Timed objects and containers | `containers/timed.hpp` | [timed.md](timed.md) | `ashprenger::timed` | Boost.Asio |
| TCP/TLS stream | `streams.hpp`, `streams/tcp_stream.hpp`, `streams/tls.hpp`, `streams/proxy.hpp` | [tcp_stream.md](tcp_stream.md) | `ashprenger::streams` | Boost.Asio, OpenSSL |
| Telegram bots and Mini Apps | `telegram.hpp`, `telegram/*.hpp` | [telegram.md](telegram.md) | `ashprenger::telegram` | Boost.Asio, OpenSSL, `json`, `streams` |

Every component can be taken alone: copy its files (and the ones in the "Needs" column) or link the CMake target.
The components do not include each other except where the table says so.

The examples of this repository show the public API of every component and link nothing but its target:
`examples/containers.cpp`, `examples/json.cpp`, `examples/timed.cpp`, `examples/streams.cpp` and the Telegram examples
(`examples/telegram_echo_bot.cpp`, `examples/telegram_webhook_bot.cpp`, `examples/telegram_mini_app.cpp`,
`examples/telegram_simplified_bot.cpp`, each with an offline `--demo` self-test). The compact Bot API code generator is
`tools/generate_telegram_api.py` (schema `tools/telegram_api_schema.yaml`).

## Installation contents

`cmake --install` puts the headers into `<prefix>/include/ashprenger`, the export and package config into
`<prefix>/lib/cmake/ashprenger` (or `lib64`, as `GNUInstallDirs` decides), and `LICENSE` together with this folder's
`*.md` documents into `<prefix>/share/doc/ashprenger`. The install excludes `.DS_Store`, `Thumbs.db` and editor swap
files, so a macOS working copy does not put Finder metadata into the prefix.

## Known limitations

* `value` as an array container throws for non-arrays; do not call `size()` on a value of unknown type.
* The DOM parser (`parse`, `parse_value`) reads a whole document into memory and builds the tree; for large documents
  use the SAX parser (`parse_sax`, J14), which reads the stream in chunks and builds no tree. `parse()` still requires
  an object at the top level, while `parse_value()` and `parse_sax()` accept any JSON value.
* `timed_container` operations are asynchronous (see [timed.md](timed.md)).
* `parse_options::max_depth` protects only the parsers. Values built by hand (a deep `emplace_path`, a deep merge, nested
  containers) are walked recursively by `dump()`, `merge()`, `operator==` and `as<T>()`, so a very deep hand-made tree
  can exhaust the stack.
* The stream checks CRL files, CRL Distribution Points and OCSP when asked (`tls_options::check_revocation`); the
  network request for OCSP/CRL-DP is synchronous inside the handshake and has a short timeout, so a user who needs a
  non-blocking network path should pre-fetch CRLs, use a `crl_file`, supply a stapled OCSP response, or run the
  responder away from the stream's `io_context`; `streams::clear_crl_cache()` drops the parsed CRL cache.
* `find_package(ashprenger)` without `COMPONENTS` requests the dependencies of all installed components (documented
  above); name `COMPONENTS` for a minimal dependency set.

---

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
Author: Alexander Shprenger <alexander@shprenger.com>
License: MIT (see [LICENSE](../LICENSE)).
