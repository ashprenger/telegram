> **Component documentation.** Files to take: `telegram.hpp`, the folder `telegram/` (`error.hpp`, `types.hpp`,
> `keyboard.hpp`, `files.hpp`, `args.hpp`, `builders.hpp`, `crypto.hpp`, `mini_app.hpp`, `mini_app_http.hpp`, `l10n.hpp`,
> `http_client.hpp`, `api.hpp`, `generated_methods.hpp`, `http_server.hpp`, `bot.hpp`, `screen_session.hpp`,
> `dialog.hpp`, `user_cache.hpp`, `mock_bot_api.hpp`, `awaitable.hpp`, `sync.hpp`) and their dependencies `json/`,
> `streams/`,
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
  * [Ephemeral screen sessions (`screen_session.hpp`)](#ephemeral-screen-sessions-screen_sessionhpp)

## Files

| Header | Content |
|---|---|
| `telegram/error.hpp` | `telegram::error` (`code`, `api_code`, `description`, `parameters`, `retry_after()`, `migrate_to_chat_id()`), `errc` |
| `telegram/types.hpp` | `user`, `chat`, `message`, `callback_query`, `inline_query`, `web_app_data`, `update`, `file`, `parse_command` |
| `telegram/keyboard.hpp` | `inline_keyboard_markup`, `reply_keyboard_markup`, `inline_keyboard_button::mini_app`, `keyboard_button::mini_app`, menu buttons |
| `telegram/crypto.hpp` | HMAC-SHA256, SHA-256, hex, base64url, constant-time compare, Ed25519 verify (OpenSSL) |
| `telegram/mini_app.hpp` | `mini_app::init_data`, `validate_init_data`, `verify_init_data_signature`, `form_decode`/`form_encode` |
| `telegram/http_client.hpp` | asynchronous HTTP/1.1 client on `streams::tcp_stream` (HTTP and HTTPS, keep-alive pool, chunked, timeout, request validation, `request_id`/`cancel_request`) |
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
* bad `api_options::base_url` — `errc::invalid_base_url`, empty token — `errc::empty_token`;
* invalid HTTP request data (method/target/header with CR/LF or spaces, malformed `download_file` path) —
  `errc::invalid_request`; invalid requests are rejected before anything is written to the socket;
* unsupported/malformed response framing (`Transfer-Encoding` other than `chunked`, any `Content-Encoding` other than
  `identity`) — `errc::invalid_response`; compressed responses are not supported;
* unexpected internal exception while a `screen_session` task is executing — `errc::internal_error` (delivered to the
  `send_message` callback or `on_error`)

`err.ok()` is `true` when neither a transport nor an API error happened.

## API client

`api_options`: `base_url` (`https://api.telegram.org`, or `http://127.0.0.1:8081` for the local Bot API server, or any
mock/proxy URL; ASCII only, no spaces/control characters), `tls` (`streams::tls_options`), `connect_timeout` (15 s), `request_timeout` (60 s),
`polling_grace` (15 s added to the getUpdates timeout), `max_connections` (8, enough for long polling and normal
traffic at the same time), `keep_alive`, `max_response_size`.

`set_file_pool_workers(n)` configures the process-wide file worker pool (must be called before the first upload/download).
Most `api` methods return `http_client::request_id` (including moderation/media-group methods) so they can be cancelled
via `api::cancel_request()`; `download_file_by_id` returns the `getFile` request id and `api::send_media_group_upload`
returns the multipart request id. `api::create(executor, token, options)` returns `shared_ptr<api>`. The callbacks run on the strand of the HTTP client
and are serialized. `http_client::async_request()` returns a `request_id`; `reserve_request_id()` gives an RAII `request_reservation` for
ids submitted later via `async_request_with_id()` (unknown ids are rejected with `invalid_request`);
`http_client::cancel_request(id)` cancels a queued or in-flight request with `operation_aborted`; `api::cancel_request(id)`
also cancels the background write of `download_file_to_path` (writes go to a temporary file and are renamed on success;
on cancel/write error the temp file is removed and the callback gets `operation_aborted`/`errc::file_error`).
`http_client::shutdown()` fails queued/in-flight and later requests with `operation_aborted`; user callback exceptions
are swallowed so they cannot escape into an Asio handler. A request reusing an idle keep-alive connection is retried
once on a fresh connection if that connection turns out to be stale before the response starts;
`http_client_options::retry_stale_connection` (default true) and `allow_non_idempotent_retry` (default false — POST is
retried only when enabled) control this. Responses with 204/304 and HEAD responses are treated as having no body, and
malformed status codes outside 100..599 are rejected with `invalid_response`. Method groups:

* generic: `async_call(method, json::object params, cb(error, json::value result))`,
  `async_call_multipart(method, params, files, cb)` for uploading local files
  (`file_upload{field_name, filename, content_type, data}`; the multipart body is assembled on the background file
  worker); invalid HTTP request data is rejected with `errc::invalid_request`;
* `get_me`, `get_updates(get_updates_options, cb(error, std::vector<update>))` (returns
  `http_client::request_id`; non-array `result` is reported as `errc::invalid_response`);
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
| `on_polling_error`, `on_handler_error` | polling errors (401/404 stop polling; others retry with exponential backoff), exceptions thrown by handlers; callbacks of `set_commands`/`set_mini_app_menu`/`start_polling_clean` are also delivered on the bot strand |

Contexts (`message_context`, `callback_context`, `inline_context`, `web_app_context`) hold references valid during the
call and a `shared_ptr<api> tg` to answer asynchronously. `async_dispatch(update, done)` routes one update on the
strand; `start_polling(polling_options)` / `stop_polling()` run long polling, updating the offset past the last
`update_id` (`stop_polling()` also cancels the in-flight `getUpdates` request). Handler/middleware registration methods
and `set_username()` are protected by a recursive mutex, so they may be called from another thread even while
polling. `attach_webhook(http_server&, path, secret_token)` registers `POST <path>`: validates
`X-Telegram-Bot-Api-Secret-Token`, parses the update, answers `200 {"ok":true}` (or 401/400).

## HTTP server

`http_server::create(executor, http_server_options{address, port, max_header_size, max_body_size, backlog,
read_timeout, write_timeout, response_timeout, max_connections})`: `read_timeout` (30 s, 0 disables) closes connections
that did not finish sending headers+body in time, `write_timeout` (30 s, per response/chunk) closes stalled response
writes, `response_timeout` (60 s, 0 disables) answers 504 when a route handler never calls `respond()` (the timer runs on the
server strand, so a handler that blocks the strand synchronously cannot be preempted), and
`max_connections` (1024, 0 unlimited) answers excess connections with 503. Handler/route registration is synchronized;
dispatch works on snapshots, so handlers may register/remove handlers safely.
`add_route(method, path, handler(request, respond))` (a handler may call `respond` later from another callback; it is
thread-safe and called once; duplicate `Content-Length` headers are rejected with 400, `Expect: 100-continue` is
answered with an interim `100 Continue` before the body is read, other `Expect` values get 417),
`serve_static(url_prefix, directory)` (empty directory is rejected with `std::invalid_argument`) (GET files, `index.html` for `/`, traversal and symlinks escaping the root rejected with 403, NUL bytes in
the path with 400), `async_start(cb(error, port))`, `stop()`, `port()`, `running()`. Middleware `next()` is single-use
per middleware invocation. Response header names/values containing CR/LF or other control characters are dropped
before writing, so route code cannot inject response headers. Answers one request per connection with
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
`photo_file_id()`, `to_json()` serializes all modeled fields; unmodeled media kinds are omitted), `chat_member_updated`
(`my_chat_member`/`chat_member` updates: `chat_info`, `from`, `date`, `old_chat_member`, `new_chat_member`), `update`
(`user()`, `chat_id()`, `kind()`).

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
include/ashprenger/telegram/generated_methods.hpp` (stdlib-only script, 14 compact methods by default). Optional
boolean fields of generated args are `std::optional<bool>` so an explicit `false` (e.g. `send_poll` `is_anonymous =
false`, whose Bot API default is `true`) is sent while `std::nullopt` omits the field.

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
(its completion bridge uses a local strand, so it is safe on a multi-threaded `io_context`),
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
`delete_webhook`, `set_chat_menu_button`, `set_mini_app_menu`; `set_timeout(ms)`; on timeout the in-flight request is
cancelled via `http_client::cancel_request()` (including local-file uploads, whose request id is reserved before
reading the file); errors throw `error_exception`.
`sync::bot(token, options)` registers handlers (forwarded synchronously to the io thread), `api()` returns a blocking
client bound to the same thread, `start_polling`/`start_polling_clean`/`stop_polling`, `run({signals})`, `stop()`.
Calling a blocking method from the adapter's io thread (e.g. inside a handler) throws `std::logic_error` instead of
deadlocking; handlers should use async context helpers (`ctx.reply`, ...).

### Dialogs, localization, cache and test harness

`dialog_manager::create(default_ttl)`; `attach(bot)` registers middleware; `ask(chat_id|ctx, prompt, handler, ttl,
prompt_callback)` stores a one-shot handler for the next non-command message and optionally reports prompt send
results through the Bot API message callback; `waiting(chat_id)`, `cancel`, `clear`, `size`.
`l10n::catalog` supports `add`, `add_many`, `tr(lang, key)`, `tr(lang, key, {{name, value}})` (single-pass placeholder
substitution; substituted values are not re-scanned), language fallback
(`ru-RU` -> `ru` -> fallback), missing key returns key. `user_cache(ttl, max_entries = 100000)` has `remember(user|update)`, `find`, `contains`, `erase`, `clear`, `size`,
`set_ttl`, `purge_expired`; expired entries are purged and the cache is bounded (evicts the entry closest to expiry).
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

// On /start: cancel whatever is queued/in flight and show the fresh menu.
my_bot->on_command("start", [ui](const message_context& ctx, const std::vector<std::string>&) {
    ui->reset(ctx.chat_id());
    ui->show_menu(ctx.chat_id(), screen{.title = "Welcome", .rows = {}});
});
```

#### Data types and options

* `screen_button{key, text}` / `screen_button::callback(key, text)` — `key` is the stable `callback_data` (1..64 bytes,
  never a localised label); `text` is the visible label. `show_menu` validates every key synchronously and throws
  `std::invalid_argument` for an empty or overlong key.
* `screen` — `title` plus `rows` of `screen_button`; fluent `add_row(row)` and `add_button(button)` (appends to the
  last row), `has_buttons()`. Empty rows are skipped when the keyboard is built; a screen with no non-empty rows is
  sent as a plain text prompt without a keyboard.
* `screen_show_options` — per-show `message` (`send_options`: parse mode, notifications, links preview, `extra`, ...)
  and an optional `replace_delay` override (`0 ms` disables the pause). `message.reply_markup` is always replaced by
  the keyboard derived from the screen (or cleared for a prompt), so copied `send_options` cannot leak an old keyboard.
* `screen_session_options` — default `replace_delay` (500 ms) and `on_error(const error&)`, called on the chat strand
  for API failures of renders and of `send_message()` calls without a callback. Exceptions thrown by `on_error` are
  swallowed; without it, errors are dropped silently. Cancellations go to `send_message` callbacks, not to `on_error`.
* `screen_session_manager::create(executor, api, options)` — returns `shared_ptr`; throws `std::invalid_argument` when
  `api` is null. `api_client()` exposes the underlying `shared_ptr<api>`.

#### Operations

* `show_menu(chat_id, screen, options)` — deletes the live menu, waits the replace delay (manager default unless
  overridden per call), then sends the new screen and remembers its message id. Every call advances a per-chat
  generation: a render that is still waiting in the queue is coalesced (replaced in place by the newest screen), a
  render superseded before its delay skips the wait, and a render sleeping in its delay is woken immediately via
  `delay_timer.cancel()`, notices it is stale and exits without sending. The newest render pays its delay only once
  (a replacement issued during a delay does not stack the old and new delays).
* `delete_menu(chat_id)` — removes the live menu task-ordered with other operations. Idempotent; a missing or
  already-deleted menu and `deleteMessage` errors ("message to delete not found", too old) are ignored.
* `delete_message(chat_id, message_id)` — deletes a stray user message in the same ordered queue without touching
  the tracked live-menu id; errors are ignored.
* `send_message(chat_id, text, options, cb)` — text message serialized with the menu operations. When `cb` is set it
  runs on the chat strand for both success and failure and replaces `on_error` for that message; otherwise failures go
  to `on_error`. A `cb` whose operation is cancelled while queued (by `reset()`, `stop()` or `forget()`) or while in
  flight (by `stop()`) is invoked with `boost::asio::error::operation_aborted` in `error::code` and a description
  naming the cancelling call; exceptions from `cb` are swallowed.
* `reset(chat_id)` — starts a new epoch (for `/start`): clears queued tasks, wakes a pending replace delay and queues
  deletion of the live menu. Queued `send_message` callbacks are invoked with `operation_aborted` (reason mentions
  `reset`). An in-flight HTTP call cannot be cancelled, so it is allowed to finish: a render whose `sendMessage`
  completes after reset has its result discarded by the epoch check, deletes its orphan menu message and is never
  recorded as live; an already in-flight `send_message` still delivers its real result to `cb`. Operations requested
  after reset run in the new epoch and keep their order behind the in-flight task.
* `stop()` — stops accepting new operations immediately: `stopped_` is set synchronously under the state mutex, so
  no queued or later-strand operation starts, pending delays are cancelled, queued and in-flight `send_message`
  callbacks receive `operation_aborted`, render results/errors are suppressed, and `live_message_id()` is cleared.
  `stop()` does not delete the live menu message from the chat; call `delete_menu()` before `stop()` if the menu should
  disappear. In-flight HTTP requests cannot be
  cancelled and are allowed to wind down (an in-flight render also best-effort deletes its orphan message); `stop()`
  does not join or wait, repeated calls are no-ops, and the caller still owns the executor and `api`/`http_client`
  and must keep them alive until no work remains.
* `live_message_id(chat_id)` — thread-safe snapshot of the current live menu id (`std::nullopt` if none). It is
  cleared as soon as deletion starts and set only after a successful send, so a failed render leaves `std::nullopt`.
* `forget(chat_id)` — closes the chat and frees its state: cancels queued work (queued `send_message` callbacks get
  `operation_aborted`, reason mentions `forget`), deletes the live menu on the old strand and only after that erases
  the state from the map. Operations requested after `forget()` while this cleanup is still running are held in
  `after_forget` and re-dispatched in order onto a fresh state once the old one is gone, so an old delete and a new
  render never interleave across strands; `live_message_id` is `std::nullopt` until the fresh render succeeds.

#### Threading, lifetime and scope

* Public methods are thread-safe: they look up state under a mutex and post work to the chat strand. All per-chat
  fields (queue, epoch, generation, menu id) are touched only on that strand by task handlers and the single worker.
* Tasks and workers hold `shared_ptr` to the manager, so pending work keeps it alive; all callbacks run on the chat
  strand and never inline in the calling thread. One worker per chat drains the FIFO queue sequentially; different
  chats run concurrently, so a slow chat does not block others.
* Per-chat state stays in the manager's map until `stop()` or `forget(chat_id)`; long-running bots with many
  short-lived chats should call `forget()` when a conversation ends.
* Navigation stacks, roles/rights, input prompts, localisation and callback routing stay in the application (they
  build screens and react to callbacks); the manager is transport-only.

`tests/screen_session_test.cpp` (`screen_session_unit`) covers the initial screen, replacement order, stable callback
keys and empty-keyboard prompts (including stale `reply_markup` clearing), key validation, coalescing and stale
renders, waking a stale render during its delay without stacking delays, ordering of delete/text/menu operations,
independent chats, reset during a pending render and cancellation of queued `send_message` callbacks, error
reporting/ignored deletes, `stop()` dropping the queue and cancelling callbacks, and `forget()` followed immediately
by a new `show_menu()` ordering the old delete before the fresh render on the in-process mock Bot API.

## Tests and examples (updated)

`tests/telegram_test.cpp` (`telegram_unit`) keeps the original core coverage plus HTTP client request validation,
shutdown/cancel lifecycle and Mini App strict parsing. `tests/telegram_extras_test.cpp` (`telegram_extras_unit`)
covers builders/models/types (including `user` boolean fields, `contact::user_id`, `message::to_json` and
`chat_member_updated`), l10n/cache (including `max_entries` eviction)/files, named args and new typed methods, generated
methods (explicit `false` for optional booleans), upload from disk and downloads, media group upload, context helpers,
router filters/middleware/off, command/menu helpers, clean polling and `run_bot`, Mini App `with_user`
guard/CORS/middleware/streaming static/symlink+NUL protection, `awaitable`, `sync` (including deadlock guard and
timeout cancellation), dialogs, l10n in contexts and the public mock harness. `tests/screen_session_test.cpp`
(`screen_session_unit`) covers the ephemeral screen sessions described above.

Examples: `examples/telegram_echo_bot.cpp`, `examples/telegram_webhook_bot.cpp`, `examples/telegram_mini_app.cpp`
(now uses `mini_app::with_user`/`serve`/`send_mini_app_button`/`set_mini_app_menu`),
`examples/telegram_simplified_bot.cpp` (ergonomic layer: context helpers, filters, middleware, dialogs, l10n, commands,
lifecycle). All have `--demo` modes registered in CTest.

---

Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
Author: Alexander Shprenger <alexander@shprenger.com>
License: MIT (see [LICENSE](../LICENSE)).
