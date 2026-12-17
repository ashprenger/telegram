> **Component documentation.** Files to take: `telegram.hpp`, the folder `telegram/` (`error.hpp`, `types.hpp`,
> `keyboard.hpp`, `files.hpp`, `args.hpp`, `builders.hpp`, `crypto.hpp`, `mini_app.hpp`, `mini_app_http.hpp`, `l10n.hpp`,
> `http_client.hpp`, `api.hpp`, `generated_methods.hpp`, `http_server.hpp`, `bot.hpp`, `dialog.hpp`, `user_cache.hpp`,
> `mock_bot_api.hpp`, `awaitable.hpp`, `sync.hpp`) and their dependencies `json/`, `streams/`,
> `containers/unordered_map.hpp`; the generator is `tools/generate_telegram_api.py` with
> `tools/telegram_api_schema.yaml`. Dependencies: Boost.Asio, OpenSSL (through `ashprenger::streams` and for
> HMAC/Ed25519), Threads. Namespace: `ashprenger::telegram`. CMake: link `ashprenger::telegram`.
> Index: [system.md](system.md).

# Telegram bots and Mini Apps (`ashprenger::telegram`)

An asynchronous Telegram Bot API client, update dispatcher and Mini App backend on Boost.Asio in the style of the rest
of the library: `shared_ptr` handles, `async_*` methods with callbacks, a strand per object and never a callback called
inside the call that started the operation.

```cpp
#include <ashprenger/telegram.hpp>
using namespace ashprenger::telegram;

asio::io_context io;
auto my_bot = bot::create(io.get_executor(), std::getenv("TELEGRAM_BOT_TOKEN"));
my_bot->on_command("start", [](const message_context& ctx, const std::vector<std::string>&) {
    ctx.reply("Привет!", send_options{.parse_mode = parse_modes::html});
});
my_bot->start_polling();
io.run();
```

## Contents

* [Files](#files)
* [Errors](#errors)
* [API client](#api-client)
* [Bot dispatcher](#bot-dispatcher)
* [HTTP server](#http-server)
* [Telegram Mini Apps](#telegram-mini-apps)
* [Tests and examples](#tests-and-examples)
* [Ergonomic layer (simplified API)](#ergonomic-layer-simplified-api)
  * [Context helpers and builders](#context-helpers-and-builders)
  * [Named arguments and new typed methods](#named-arguments-and-new-typed-methods)
  * [Files and downloads](#files-and-downloads)
  * [Router, subscriptions and middleware](#router-subscriptions-and-middleware)
  * [Commands, menu, lifecycle](#commands-menu-lifecycle)
  * [Mini App HTTP helpers](#mini-app-http-helpers)
  * [Coroutines (`awaitable.hpp`)](#coroutines-awaitablehpp)
  * [Blocking adapter (`sync.hpp`)](#blocking-adapter-synchpp)
  * [Dialogs, localization, cache and test harness](#dialogs-localization-cache-and-test-harness)

## Files

| Header | Content |
|---|---|
| `telegram/error.hpp` | `telegram::error` (`code`, `api_code`, `description`, `parameters`, `retry_after()`, `migrate_to_chat_id()`), `errc` |
| `telegram/types.hpp` | `user`, `chat`, `message`, `callback_query`, `inline_query`, `web_app_data`, `update`, `file`, `parse_command` |
| `telegram/keyboard.hpp` | `inline_keyboard_markup`, `reply_keyboard_markup`, `inline_keyboard_button::mini_app`, `keyboard_button::mini_app`, menu buttons |
| `telegram/crypto.hpp` | HMAC-SHA256, SHA-256, hex, base64url, constant-time compare, Ed25519 verify (OpenSSL) |
| `telegram/mini_app.hpp` | `mini_app::init_data`, `validate_init_data`, `verify_init_data_signature`, `form_decode`/`form_encode` |
| `telegram/http_client.hpp` | asynchronous HTTP/1.1 client on `streams::tcp_stream` (HTTP and HTTPS, keep-alive pool, chunked, timeout) |
| `telegram/api.hpp` | `api` — Bot API methods, generic `async_call`/`async_call_multipart` |
| `telegram/http_server.hpp` | `http_server` — routes, static files, request/response helpers |
| `telegram/bot.hpp` | `bot` — handlers, long polling, webhook attachment, middleware, callback filters, context helpers |
| `telegram/screen_session.hpp` | `screen_session_manager` — ephemeral live-menu sessions (one message per chat, disappearing buttons, per-chat serialized actor) |
| `telegram/files.hpp` | `file_source` (`from_path`, `from_data`, MIME guessing) for uploads |
| `telegram/args.hpp` | `parse_mode`, `chat_ref`, named `*_args` structs, `link_preview_options`, `reply_parameters`, `upload_media` |
| `telegram/builders.hpp` | fluent keyboard/inline-result builders and callback_data validation |
| `telegram/l10n.hpp` | `l10n::catalog` with language fallback and `{name}` placeholders |
| `telegram/mini_app_http.hpp` | `mini_app::with_user`, `authenticate`, `serve`, `set_menu_button`, JSON errors |
| `telegram/dialog.hpp` | `dialog_manager` — one-shot next-message conversations via middleware |
| `telegram/user_cache.hpp` | `user_cache` — thread-safe TTL cache of users from updates |
| `telegram/mock_bot_api.hpp` | `testing::mock_bot_api` — public in-process Bot API mock on loopback |
| `telegram/awaitable.hpp` | optional C++20 coroutine adapter (`awaitable::api`, throws `error_exception`) |
| `telegram/sync.hpp` | optional blocking adapter in the style of tgbot-cpp (`sync::api`, `sync::bot`) |
| `telegram/generated_methods.hpp` | generated from `tools/telegram_api_schema.yaml` by `tools/generate_telegram_api.py` |

## Errors

Every callback receives `const telegram::error&`:

* transport/TLS error — `error.code` is a Boost.Asio / `streams` error code, `description` is its message;
* Bot API answer `{"ok": false}` — `code == errc::api_error`, `api_code` and `description` are Telegram's
  `error_code`/`description`, `parameters` keeps `parameters` (`retry_after()`, `migrate_to_chat_id()`);
* non-JSON answer with HTTP status not 2xx — `errc::http_error`, `api_code` is the HTTP status;
* malformed JSON in a 2xx answer — `errc::invalid_response`;
* request timeout — `errc::request_timeout`;
* bad `api_options::base_url` — `errc::invalid_base_url`, empty token — `errc::empty_token`.

`err.ok()` is `true` when neither a transport nor an API error happened.

## API client

`api_options`: `base_url` (`https://api.telegram.org`, or `http://127.0.0.1:8081` for the local Bot API server, or any
mock/proxy URL), `tls` (`streams::tls_options`), `connect_timeout` (15 s), `request_timeout` (60 s),
`polling_grace` (15 s added to the getUpdates timeout), `max_connections` (8, enough for long polling and normal
traffic at the same time), `keep_alive`, `max_response_size`.

`api::create(executor, token, options)` returns `shared_ptr<api>`. The callbacks run on the strand of the HTTP client
and are serialized. Method groups:

* generic: `async_call(method, json::object params, cb(error, json::value result))`,
  `async_call_multipart(method, params, files, cb)` for uploading local files
  (`file_upload{field_name, filename, content_type, data}`);
* `get_me`, `get_updates(get_updates_options, cb(error, std::vector<update>))`;
* `send_message(chat_id, text, send_options, cb(error, message))` (chat_id as `int64_t` or `std::string_view`
  `"@channel"`), `send_photo`, `send_document`, `send_photo_upload`, `send_document_upload`,
  `edit_message_text`, `delete_message`, `send_chat_action`;
* `answer_callback_query`, `answer_inline_query`, `answer_web_app_query(web_app_query_id, result, cb(error, string))`;
* `set_webhook(url, secret_token, allowed_updates, drop_pending_updates, cb)`, `delete_webhook`,
  `set_chat_menu_button(chat_id?, menu_button_json, cb)`;
* `get_file(file_id, cb(error, file))`.

`send_options` holds `parse_mode` (`parse_modes::html`, `markdown`, `markdown_v2`), `disable_notification`,
`protect_content`, `disable_web_page_preview`, `reply_to_message_id`, `allow_sending_without_reply`,
`message_thread_id`, `reply_markup` (`markup_json(keyboard)` or any JSON value) and `extra` — arbitrary Bot API
parameters merged into the request (overwrites the fields above).

```cpp
send_options options;
options.parse_mode = parse_modes::html;
options.reply_markup = markup_json(inline_keyboard_markup{}.add_row({
    inline_keyboard_button::callback("Да", "yes"),
    inline_keyboard_button::mini_app("Открыть", "https://example.org/app")}));
api->send_message(chat_id, "<b>Готово</b>", options, [](const error& err, const message& msg) { /* ... */ });
```

## Bot dispatcher

`bot::create(executor, token, api_options = {})` or `bot::create(executor, api_ptr)`. Handlers (register before
polling/webhook):

| Method | Called for |
|---|---|
| `on_command("start", h)` | message whose command matches (case-insensitive; `args` split with quotes; `"/cmd@OtherBot"` of another bot is ignored when `set_username` is set) |
| `on_web_app_data(h)` | message with `web_app_data` (reply keyboard Mini App button / `Telegram.WebApp.sendData`) |
| `on_callback_query(h)` | `callback_query`; `callback_context::answer(text, show_alert, cb)` |
| `on_inline_query(h)` | `inline_query`; `inline_context::answer(results, cache_time, is_personal, next_offset, cb)` |
| `on_text(h)` | message with text not taken by a command handler |
| `on_message(h)` | fallback message without a specific handler |
| `on_chosen_inline_result`, `on_pre_checkout_query`, `on_update` | the corresponding update / every update first |
| `on_polling_error`, `on_handler_error` | polling errors (401/404 stop polling; others retry with exponential backoff), exceptions thrown by handlers |

Contexts (`message_context`, `callback_context`, `inline_context`, `web_app_context`) hold references valid during the
call and a `shared_ptr<api> tg` to answer asynchronously. `async_dispatch(update, done)` routes one update on the
strand; `start_polling(polling_options)` / `stop_polling()` run long polling, updating the offset past the last
`update_id`. `attach_webhook(http_server&, path, secret_token)` registers `POST <path>`: validates
`X-Telegram-Bot-Api-Secret-Token`, parses the update, answers `200 {"ok":true}` (or 401/400).

## HTTP server

`http_server::create(executor, http_server_options{address, port, max_header_size, max_body_size, backlog})`:
`add_route(method, path, handler(request, respond))` (a handler may call `respond` later from another callback; it is
thread-safe and called once), `serve_static(url_prefix, directory)` (GET files, `index.html` for `/`, traversal
rejected with 403), `async_start(cb(error, port))`, `stop()`, `port()`. Answers one request per connection with
`Connection: close` and `Content-Length`; `Transfer-Encoding: chunked` requests are refused with 501. `http_request`
gives `method`, `path` (percent-decoded), `query`, `headers` (lowercase names), `header(name)`, `query_param(name)`,
`body`, `mini_app_init_data()`.

## Telegram Mini Apps

**initData validation.** `mini_app::validate_init_data(raw_init_data, bot_token, options)` computes
`secret = HMAC_SHA256(key="WebAppData", data=bot_token)` and checks the hex `hash` against
`HMAC_SHA256(key=secret, data=data_check_string)` in constant time; `data_check_string` contains all fields except `hash` and
`signature`, sorted by name, `key=value` joined by `\n`. `options` limits the age (`max_age`, default 24 h,
`check_auth_date`, `clock_skew`, `now_seconds` for tests, `parse_json_fields`). The result contains:

* `error` — `mini_app::errc` (`malformed_query`, `missing_hash`, `invalid_hash`, `expired`, `auth_date_in_future`,
  `invalid_field_json`, ...);
* `data` — `init_data` with `user`, `receiver`, `chat`, `chat_type`, `chat_instance`, `query_id`, `start_param`,
  `auth_date`, `can_send_after`, raw `fields`, `field(name)`, `data_check_string()`.

`mini_app::verify_init_data_signature(raw, public_key_hex, options)` checks the Ed25519 `signature` field for
third-party validation (`telegram_production_public_key`, `telegram_test_public_key`). `form_decode`/`form_encode`
handle `application/x-www-form-urlencoded` (`+` is a space, `%XX` bytes). `http_request::mini_app_init_data()` reads
`X-Telegram-Init-Data` or `Authorization: tma <initData>`.

**Bot API side of Mini Apps:** `inline_keyboard_button::mini_app(text, url)` and `keyboard_button::mini_app(text, url)`
build `web_app` buttons, `menu_button_web_app{text, {url}}` builds the chat menu button
(`set_chat_menu_button`), `web_app_data` parses the data sent by `Telegram.WebApp.sendData` or the reply keyboard
button, `api::answer_web_app_query(web_app_query_id, result, cb)` answers an inline-mode Mini App query and returns
`inline_message_id`.

**Backend pattern** (see `examples/telegram_mini_app.cpp` and `telegram/mini_app/`): an `http_server` serves the
static frontend and API routes; every API route checks `request.mini_app_init_data()` with
`mini_app::validate_init_data(..., token, {...})` and returns 401 on failure. `telegram/mini_app/` contains the
example frontend (`index.html`, `app.js`, `styles.css`) that uses `https://telegram.org/js/telegram-web-app.js`,
sends `X-Telegram-Init-Data` and calls `MainButton`/`sendData`.

## Tests and examples

`tests/telegram_test.cpp` (`telegram_unit` in CTest) runs on the loopback only: a mock Bot API server built on
`http_server` (plus raw sockets for chunked and EOF-delimited responses), checks of the data model, keyboards, Mini App
HMAC/Ed25519 validation, HTTP client timeouts/concurrency, Bot API typed calls, multipart upload, dispatcher routing,
polling offset/stop, 401 handling, webhook secret/JSON validation, static files and traversal protection. Each test has
a 15 s watchdog.

Examples (each has an offline `--demo` mode that is also a CTest test):

* `examples/telegram_echo_bot.cpp` — long polling bot: commands, inline/reply keyboards, callbacks, inline queries,
  Mini App buttons, `web_app_data`, menu button;
* `examples/telegram_webhook_bot.cpp` — webhook bot on `http_server` with a secret token and `/health`;
* `examples/telegram_mini_app.cpp` — Mini App backend (static frontend + `/api/me`, `/api/feedback`), bot with inline
  button, reply keyboard button and menu button.

The Russian PDF guide lives in `telegram/telegram_guide_ru.pdf` (source `telegram/telegram_guide_ru.html`).

## Ergonomic layer (simplified API)

The core asynchronous API stays unchanged; the following helpers are additive.

### Context helpers and builders

`message_context` / `web_app_context`: `reply_html`, `reply_markdown`, `edit_text`, `delete_message`, `typing`,
`send_mini_app_button(prompt, button_text, url, as_reply_keyboard, options, cb)`, `message_copy()`, `update_copy()`,
`chat_id()`, `user_id()`, `is_private()`, `text()`, `language_code()`, `tr(catalog, key, args)`.
`callback_context`: `answer_toast`, `answer_alert`, `edit_text` (also for `inline_message_id`), `delete_message`,
`typing`, `data()`, `chat_id()`, `user_id()`, `message_copy()`, `update_copy()`, `tr`.
`inline_context`: `query_copy()`, `update_copy()`, `user_id()`, `tr`. `web_app_context`: `payload()`, copies, `tr`.

`send_options` is fluent: `.html()`, `.markdown()`, `.markdown_v2()`, `.parse(parse_mode)`, `.silent()`, `.protect()`,
`.disable_preview()`, `.reply_to(id)`, `.thread(id)`, `.markup(keyboard|json)`, `.link_preview(link_preview_options)`,
`.reply(reply_parameters)`, `.param(name, value)`. `parse_mode` is also an enum (`parse_mode::html`, ...).
`builders::inline_keyboard`, `callback_button`/`url_button`/`web_app_button` (callback_data validated: 1..64 bytes),
`reply_keyboard`, `text_button`/`contact_button`/`location_button`/`reply_web_app_button`,
`inline_result::article/photo/document`. `types.hpp` adds `bot_command`, `chat_member` and convenience methods on
`message` (`chat_id()`, `sender_id()`, `is_private()`, `text_or_empty()`, `document_file_id()`, `photo_best()`,
`photo_file_id()`), `update` (`user()`, `chat_id()`).

### Named arguments and new typed methods

`args.hpp` gives aggregates usable with C++20 designated initializers: `send_message_args`, `edit_message_text_args`,
`delete_message_args`, `send_chat_action_args`, `send_photo_args`, `send_document_args`,
`answer_callback_query_args`, `answer_inline_query_args`, `set_webhook_args`, `set_chat_menu_button_args`,
`copy_message_args`, `send_media_group_args`, `set_my_commands_args`, `ban_chat_member_args`,
`get_chat_member_args`, `get_chat_args`, `pin_chat_message_args`, plus `link_preview_options`, `reply_parameters`,
`input_media`, `upload_media`. Chat ids use `chat_ref` (`chat_id(42)` or `chat_id("@channel")`).

New typed `api` methods: `send_message(args)`, `edit_message_text(args)`, `delete_message(args)`,
`send_chat_action(args)`, `send_photo(args)`, `send_document(args)`, `copy_message(args)`, `send_media_group(args)`,
`send_media_group_upload(chat_id, vector<upload_media>, ...)`, `set_my_commands(vector/initializer_list/args)`,
`get_my_commands`, `get_chat`, `get_chat_member`, `ban_chat_member`, `unban_chat_member`, `pin_chat_message`,
`unpin_chat_message`. `generated::*` free functions (e.g. `generated::send_poll(tg, {.chat_id=..., .question=...,
.options={...}}, cb)`) come from `tools/generate_telegram_api.py tools/telegram_api_schema.yaml
include/ashprenger/telegram/generated_methods.hpp` (stdlib-only script, 14 compact methods by default).

### Files and downloads

`file_source::from_path(path, mime = {})` guesses the filename/MIME and reads the file in the API background worker
(the `io_context` thread is not blocked); `from_data(filename, bytes, mime = {})` holds bytes. They can be passed to
`send_photo`/`send_document` overloads (with or without a callback as the third argument) and to `send_photo_args`/
`send_document_args` via `std::variant<std::string, file_source>`. `download_file(file_path, cb(error, string))`,
`download_file_to_path(file_path, destination, cb)`, `download_file_by_id(file_id, cb)`.

### Router, subscriptions and middleware

`on_command(name, description, handler)` and `add_command(name, handler, description)` (multiple listeners; `on_command`
still replaces as before), `on_command(initializer_list, handler)`, `off(subscription_id)` for any `on_*`/`add_*`/`use`
handler. Callback routing: `on_callback(exact, h)`, `on_callback_prefix(prefix, h)`,
`on_callback_regex(pattern, h)` (filters run before the general `on_callback_query`; all matching filters are called).
`use(middleware)` adds a synchronous middleware chain before `on_update`/routing: middleware signature
`void(middleware_context&, const std::function<void()>& next)`; not calling `next()` consumes the update.

### Commands, menu, lifecycle

`bot::set_commands(initializer_list/vector, language_code, cb)`, `set_commands_from_handlers(language_code, cb)` (uses
descriptions of `on_command`/`add_command`), `set_mini_app_menu(text, url, cb)`, `start_polling_clean(options, cb)`
(`deleteWebhook(true) -> getMe -> set_username -> start_polling`), free `run_bot(io, bot, signals = {SIGINT, SIGTERM},
threads = 1)`.

### Mini App HTTP helpers

`mini_app::authenticate_request(request, token, options)` and `mini_app::authenticate` return `error`/`data`;
`mini_app::with_user(token, options, handler)` (or without options using 24h max_age) builds a route handler that
reads `X-Telegram-Init-Data`/`Authorization: tma ...`, validates it and answers `401` JSON on failure;
`mini_app::unauthorized(code, description)`, `mini_app::error_json`, `mini_app::serve(server, prefix, dir)`,
`mini_app::web_app_button`, `mini_app::reply_web_app_button`, `mini_app::menu_button`, `mini_app::set_menu_button(tg, ...)`,
`mini_app::article(...)`.

`http_server_options::cors_enabled` adds `Access-Control-Allow-*` headers and answers `OPTIONS` with 204.
`http_server::use(middleware)` (signature `void(const http_request&, const respond_cb&, const std::function<void()>&
next)`), `add_route_prefix(method, prefix, handler)`, streaming static files via `http_response::file(status, path,
content_type)` in 64 KiB chunks (no whole-file read), `http_client_response::headers` (lowercase map).

### Coroutines (`awaitable.hpp`)

`awaitable::api` wraps `shared_ptr<api>` and provides `co_await`-able methods: `get_me`, `call`, `call_multipart`,
`get_updates`, `send_message`, `send_photo`, `send_document`, `edit_message_text`, `delete_message`,
`send_chat_action`, `answer_callback_query`, `answer_inline_query`, `answer_web_app_query`, `set_webhook`,
`delete_webhook`, `set_chat_menu_button`, `set_my_commands`, `get_file`, `get_chat`, `download_file`, `copy_message`,
`set_mini_app_menu`. Errors are thrown as `telegram::error_exception` (`details()`, `api_code()`, `code()`).
`awaitable::spawn(executor, coroutine, completion)` helps with `co_spawn`.

### Blocking adapter (`sync.hpp`)

`sync::api(token, options)` owns an io_context in a background thread and blocks: `get_me`, `call`, `call_multipart`,
`get_updates`, `send_message(args)`, `edit_message_text`, `delete_message`, `send_chat_action`,
`answer_callback_query`, `answer_inline_query`, `answer_web_app_query`, `send_photo`, `send_document`, `get_file`,
`get_chat`, `get_my_commands`, `set_my_commands`, `download_file`, `download_file_to_path`, `set_webhook`,
`delete_webhook`, `set_chat_menu_button`, `set_mini_app_menu`; `set_timeout(ms)`; errors throw `error_exception`.
`sync::bot(token, options)` registers handlers (forwarded synchronously to the io thread), `api()` returns a blocking
client bound to the same thread, `start_polling`/`start_polling_clean`/`stop_polling`, `run({signals})`, `stop()`.
Calling a blocking method from the adapter's io thread (e.g. inside a handler) throws `std::logic_error` instead of
deadlocking; handlers should use async context helpers (`ctx.reply`, ...).

### Dialogs, localization, cache and test harness

`dialog_manager::create(default_ttl)`; `attach(bot)` registers middleware; `ask(chat_id|ctx, prompt, handler, ttl)` stores
a one-shot handler for the next non-command message; `waiting(chat_id)`, `cancel`, `clear`, `size`.
`l10n::catalog` supports `add`, `add_many`, `tr(lang, key)`, `tr(lang, key, {{name, value}})`, language fallback
(`ru-RU` -> `ru` -> fallback), missing key returns key. `user_cache(ttl)` has `remember(user|update)`, `find`,
`contains`, `erase`, `clear`, `size`, `set_ttl`.
`testing::mock_bot_api::create(executor, token = "TEST_TOKEN", options = {})`: `on(method, result_handler)`,
`on_error(method, code, description, parameters)`, `on_http(method, raw_handler)`, `on_file(path, content)`,
`start(cb(error, port))`, `stop()`, `base_url()`, `client_options()`, `make_api(executor)`, `make_bot(executor)`,
`recorded()`, `recorded(method)`, `request_count(method)`, `clear_records()`.

### Ephemeral screen sessions (`screen_session.hpp`)

`screen_session_manager` implements the "disappearing buttons" pattern on top of the asynchronous `api`: every chat
has one live inline-keyboard message, and showing the next screen deletes the previous one first. A per-chat strand
and FIFO task queue serialize UI operations, so `delete_menu()`, `send_message()` and `show_menu()` keep the order in
which they were called, while different chats stay independent.

```cpp
auto ui = screen_session_manager::create(io.get_executor(), my_bot->api_client(),
    screen_session_options{.replace_delay = std::chrono::milliseconds(500),
                           .on_error = [](const error& e) { std::cerr << e.message() << '\n'; }});

screen view;
view.title = "Main menu";
view.add_row({screen_button::callback("__help__", "Help"), screen_button::callback("back", "Back")});
ui->show_menu(chat_id, std::move(view));
```

* `screen` — title plus rows of `screen_button{key, text}`; `key` is the stable `callback_data` (1..64 bytes,
  validated by `show_menu`), `text` is the visible label. An empty rows list sends a prompt without a keyboard.
* `show_menu(chat_id, screen, options)` — deletes the live menu, waits the replace delay (500 ms by default,
  overridable per call or with `0 ms`) and sends the new screen. Consecutive shows are coalesced; a render that
  becomes stale while waiting is dropped for the newest screen.
* `delete_menu(chat_id)` — removes the live menu; `delete_message(chat_id, message_id)` — removes a stray user
  message in the same ordered queue (errors are ignored).
* `send_message(chat_id, text, options, cb)` — text message serialized with the menu operations.
* `reset(chat_id)` — starts a new epoch for `/start`: cancels queued/in-flight screens and deletes the live menu.
* `stop()` — stops all workers and cancels pending delays; `live_message_id(chat_id)` returns the current menu id.

Navigation stacks, roles/rights, input prompts and action callbacks stay in the application (they build and react to
screens); `tests/screen_session_test.cpp` covers the ordering, coalescing, reset and error-reporting guarantees on the
in-process mock Bot API.

## Tests and examples (updated)

`tests/telegram_test.cpp` (`telegram_unit`) keeps the original core coverage. `tests/telegram_extras_test.cpp`
(`telegram_extras_unit`) covers builders/models/l10n/cache/files, named args and new typed methods, generated methods,
upload from disk and downloads, media group upload, context helpers, router filters/middleware/off, command/menu helpers,
clean polling and `run_bot`, Mini App `with_user` guard/CORS/middleware/streaming static, `awaitable`, `sync` (including
deadlock guard and timeout), dialogs, l10n in contexts and the public mock harness.

Examples: `examples/telegram_echo_bot.cpp`, `examples/telegram_webhook_bot.cpp`, `examples/telegram_mini_app.cpp`
(now uses `mini_app::with_user`/`serve`/`send_mini_app_button`/`set_mini_app_menu`),
`examples/telegram_simplified_bot.cpp` (ergonomic layer: context helpers, filters, middleware, dialogs, l10n, commands,
lifecycle). All have `--demo` modes registered in CTest.

---

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
Author: Alexander Shprenger <alexander@shprenger.com>
License: MIT (see [LICENSE](../LICENSE)).
