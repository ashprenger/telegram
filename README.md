# ashprenger (System)

A small header-only C++20 library with the building blocks used by the mail client, plus a full-featured
Telegram Bot API / Telegram Mini Apps component on top of Boost.Asio and OpenSSL.

* C++20 only (concepts, `<=>`, designated initializers, coroutines in the optional adapter).
* Header-only: no binary library to build or link.
* Every component is its own CMake target, so a program links only what it needs.
* License: MIT (see [LICENSE](LICENSE)).

Author: Alexander Shprenger <alexander@shprenger.com>

## Components

| Component | Headers | CMake target | Needs | Documentation |
|---|---|---|---|---|
| Containers (`vector`, `unordered_map`, `unordered_set`) | `containers/*.hpp` | `ashprenger::containers` | standard library | [docs/containers.md](docs/containers.md) |
| `ectovector` | `containers/ectovector.hpp` | `ashprenger::containers` | standard library | [docs/ectovector.md](docs/ectovector.md) |
| JSON DOM + SAX parser | `json/*.hpp` | `ashprenger::json` | `containers` | [docs/json.md](docs/json.md) |
| Timed objects and containers | `containers/timed.hpp` | `ashprenger::timed` | Boost.Asio (headers) | [docs/timed.md](docs/timed.md) |
| Async TCP/TLS streams | `streams/*.hpp` | `ashprenger::streams` | Boost.Asio, OpenSSL | [docs/tcp_stream.md](docs/tcp_stream.md) |
| **Telegram bots and Mini Apps** | `telegram.hpp`, `telegram/*.hpp` | `ashprenger::telegram` | Boost.Asio, OpenSSL, `json`, `streams` | [docs/telegram.md](docs/telegram.md) |

An overview of the whole package is in [docs/system.md](docs/system.md).

## Telegram bots and Mini Apps (`ashprenger::telegram`)

An asynchronous Telegram Bot API client, update dispatcher and Mini App backend in the Boost.Asio style:

* `telegram::api` — typed Bot API methods (`send_message`, `send_photo`, `edit_message_text`, `answer_inline_query`,
  `set_webhook`, ...), generic `async_call`/`async_call_multipart`, uploads and downloads;
* `telegram::bot` — handlers for commands, text, callbacks (exact/prefix/regex filters), inline queries, Mini App
  `web_app_data`, middleware, long polling with backoff, webhook attachment, commands/menu helpers;
* `http_server` and `http_client` — webhook endpoints, Mini App backends (routes, middleware, CORS, static files with
  traversal protection, streaming) and an HTTP/1.1(S) client with a keep-alive pool, chunked decoding and timeouts;
* Telegram Mini Apps — `initData` validation with HMAC-SHA256 and Ed25519 third-party signatures, `mini_app::with_user`
  route guard, WebApp buttons and menu buttons, a demo frontend in `telegram/mini_app/`;
* ephemeral screen sessions (`screen_session.hpp`) — one live inline-keyboard message per chat with serialized
  per-chat operations ("disappearing buttons");
* ergonomic layer — designated-initializer `*_args` structs, fluent builders, `file_source`, dialogs, localization
  catalog, user cache, generated method wrappers (`tools/generate_telegram_api.py`);
* optional adapters — C++20 coroutines (`awaitable.hpp`) and a blocking tgbot-cpp-style API (`sync.hpp`);
* test helper — an in-process `testing::mock_bot_api` server on loopback (no network, no real bot token).

### Quick start

```cpp
#include <ashprenger/telegram.hpp>
using namespace ashprenger::telegram;

int main() {
    asio::io_context io;
    auto my_bot = bot::create(io.get_executor(), std::getenv("TELEGRAM_BOT_TOKEN"));
    my_bot->on_command("start", [](const message_context& ctx, const std::vector<std::string>&) {
        ctx.reply_html("Привет! Это бот на <code>ashprenger::telegram</code>.");
    });
    my_bot->on_text([](const message_context& ctx) {
        ctx.reply("Эхо: " + ctx.msg.text_or_empty());
    });
    my_bot->start_polling();
    io.run();
}
```

CMake:

```cmake
find_package(ashprenger 0.1 CONFIG REQUIRED COMPONENTS telegram)
target_link_libraries(my_bot PRIVATE ashprenger::telegram)
```

### Examples

Every example has an offline `--demo` self-test (no network, no token) that is also registered in CTest:

| File | What it shows |
|---|---|
| [examples/telegram_echo_bot.cpp](examples/telegram_echo_bot.cpp) | Long polling bot: commands, inline/reply keyboards, callbacks, inline mode, Mini App buttons, `web_app_data`, menu button |
| [examples/telegram_webhook_bot.cpp](examples/telegram_webhook_bot.cpp) | Webhook bot on `http_server` with a secret token and `/health` |
| [examples/telegram_mini_app.cpp](examples/telegram_mini_app.cpp) | Mini App backend: static frontend, `initData` validation, `/api/me`, `/api/feedback`, bot buttons |
| [examples/telegram_simplified_bot.cpp](examples/telegram_simplified_bot.cpp) | Ergonomic layer: context helpers, filters, middleware, dialogs, l10n, commands, lifecycle |

```sh
TELEGRAM_BOT_TOKEN="123456:ABC..." ./build/example_telegram_echo_bot
./build/example_telegram_simplified_bot --demo
```

More documentation:

* [docs/telegram.md](docs/telegram.md) — component reference (English);
* [telegram/telegram_guide_ru.pdf](telegram/telegram_guide_ru.pdf) — detailed Russian guide
  ([source HTML](telegram/telegram_guide_ru.html));
* [telegram/README.md](telegram/README.md) — Mini App frontend and guide build instructions.

### Build and test

Requirements: CMake 3.21+, a C++20 compiler, Boost.Asio headers and OpenSSL. Without Boost/OpenSSL only the
`containers` and `json` components are built (JSON-only build has no external dependencies).

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
cmake --install build --prefix ~/.local
```

Useful options:

| Option | Default | Meaning |
|---|---|---|
| `ASHPRENGER_BUILD_TIMED` | `ON` | Build `ashprenger::timed` |
| `ASHPRENGER_BUILD_STREAMS` | `ON` | Build `ashprenger::streams` (needed by `telegram`) |
| `ASHPRENGER_BUILD_TELEGRAM` | `ON` | Build `ashprenger::telegram` |
| `ASHPRENGER_BUILD_TESTS` | `ON` (top level) | Build tests and register them in CTest |
| `ASHPRENGER_BUILD_EXAMPLES` | `ON` (top level) | Build the examples |
| `ASHPRENGER_BUILD_FUZZERS` | `OFF` | Build `json_fuzz` with Clang libFuzzer |

A JSON-only build:

```sh
cmake -S . -B build -DASHPRENGER_BUILD_TIMED=OFF -DASHPRENGER_BUILD_STREAMS=OFF
```

The Telegram tests (`telegram_unit`, `telegram_extras_unit`, `example_telegram_*_demo`) run entirely on loopback
with an in-process mock Bot API server; no network access or real bot token is needed. CI builds and tests the full
set on Linux and macOS, the JSON-only set on Windows/MSVC and the full set on Windows/MSYS2, plus ASan/UBSan/TSan
runs (see [.github/workflows/ci.yml](.github/workflows/ci.yml)).

## Repository layout

```
include/ashprenger/          public headers (containers/, json/, streams/, telegram/)
docs/                        component documentation
examples/                    examples for every component (each with a --demo where useful)
tests/                       unit tests, JSON corpus and the Telegram tests
tools/                       Telegram Bot API code generator and its schema
telegram/                    Russian guide (HTML + PDF) and the Mini App demo frontend
cmake/                       find_package(ashprenger) package config
```

## License

MIT. See [LICENSE](LICENSE).

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
