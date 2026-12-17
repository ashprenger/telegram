// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Asynchronous Telegram Bot API client on top of http_client (Boost.Asio + TLS).
//
// Every method is asynchronous in the Boost.Asio style: the caller passes a callback that receives telegram::error
// and the typed result. The callbacks run on the strand of the API client and never from inside the call that has
// started the request. async_call()/async_call_multipart() reach any Bot API method without a typed wrapper.

#ifndef ASHPRENGER_TELEGRAM_API_HPP
#define ASHPRENGER_TELEGRAM_API_HPP

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>

#include "args.hpp"
#include "builders.hpp"
#include "crypto.hpp"
#include "error.hpp"
#include "files.hpp"
#include "http_client.hpp"
#include "keyboard.hpp"
#include "types.hpp"

namespace ashprenger::telegram {

    // Configuration of the Bot API client: base URL, TLS options, timeouts, connection pool and response limit.
    // The default base_url is the public Telegram Bot API; point it to http://127.0.0.1:8081 for the local Bot API
    // server or to any mock/reverse proxy.
    struct api_options {
        // The Bot API server. For the local Bot API server: "http://127.0.0.1:8081"; a custom reverse proxy or a
        // test server works the same way.
        std::string base_url {"https://api.telegram.org"};
        streams::tls_options tls;
        std::chrono::milliseconds connect_timeout {15000};
        std::chrono::milliseconds request_timeout {60000};
        // Added to the timeout of getUpdates (the long polling wait itself plus the network time)
        std::chrono::milliseconds polling_grace {15000};
        std::size_t max_connections {8};
        bool keep_alive {true};
        std::size_t max_response_size {64 * 1024 * 1024};
    };

    // Parameters shared by sendMessage / sendPhoto / editMessageText and the other methods that accept them
    struct send_options {
        std::optional<std::string> parse_mode;          // parse_modes::html, parse_modes::markdown_v2...
        std::optional<bool> disable_notification;
        std::optional<bool> protect_content;
        std::optional<bool> disable_web_page_preview;
        std::optional<std::int64_t> reply_to_message_id;
        std::optional<bool> allow_sending_without_reply;
        std::optional<std::int64_t> message_thread_id;
        std::optional<json::value> reply_markup;        // markup_json(keyboard) or any raw JSON value
        // Any other Bot API parameter: inserted into the request object as is (overwrites the fields above)
        json::object extra;

        send_options& parse(const std::string_view mode) {
            if (mode.empty()) parse_mode.reset();
            else parse_mode = std::string(mode);
            return *this;
        }
        send_options& parse(const ::ashprenger::telegram::parse_mode mode) {
            const std::string_view name = parse_mode_name(mode);
            if (name.empty()) parse_mode.reset();
            else parse_mode = std::string(name);
            return *this;
        }
        send_options& html() { parse_mode = "HTML"; return *this; }
        send_options& markdown() { parse_mode = "Markdown"; return *this; }
        send_options& markdown_v2() { parse_mode = "MarkdownV2"; return *this; }
        send_options& silent(const bool value = true) { disable_notification = value; return *this; }
        send_options& protect(const bool value = true) { protect_content = value; return *this; }
        send_options& disable_preview(const bool value = true) { disable_web_page_preview = value; return *this; }
        send_options& reply_to(const std::int64_t message_id) { reply_to_message_id = message_id; return *this; }
        send_options& thread(const std::int64_t thread_id) { message_thread_id = thread_id; return *this; }
        send_options& markup(const json::value& value) { reply_markup = value; return *this; }
        send_options& markup(const json::object& value) { reply_markup = json::value(value); return *this; }
        send_options& markup(const inline_keyboard_markup& value) { return markup(value.to_json()); }
        send_options& markup(const reply_keyboard_markup& value) { return markup(value.to_json()); }
        send_options& markup(const reply_keyboard_remove& value) { return markup(value.to_json()); }
        send_options& markup(const force_reply& value) { return markup(value.to_json()); }
        send_options& link_preview(const link_preview_options& value) {
            extra.set("link_preview_options", value.to_json());
            return *this;
        }
        send_options& reply(const reply_parameters& value) {
            extra.set("reply_parameters", value.to_json());
            return *this;
        }
        template <typename T>
        send_options& param(const std::string& name, T&& value) {
            extra.set(name, std::forward<T>(value));
            return *this;
        }
    };

    namespace parse_modes {
        inline constexpr const char* html = "HTML";
        inline constexpr const char* markdown = "Markdown";
        inline constexpr const char* markdown_v2 = "MarkdownV2";
    }

    // Parameters of getUpdates (long polling): offset skips already handled updates, timeout_seconds is the server
    // side wait, allowed_updates limits the update kinds (empty means all)
    struct get_updates_options {
        std::int64_t offset {0};
        int limit {100};
        int timeout_seconds {30};
        std::vector<std::string> allowed_updates;
    };

    // One file part of a multipart/form-data request: the form field name (photo, document, ...), the filename,
    // the content type and the bytes
    struct file_upload {
        std::string field_name;
        std::string filename;
        std::string content_type {"application/octet-stream"};
        std::string data;
    };

    // Asynchronous Telegram Bot API client. Create with api::create(executor, token, options); every method takes a
    // callback that receives telegram::error and the typed result. Callbacks run on the strand of the HTTP client,
    // are serialized and never called from inside the call that started the request.
    class api : public std::enable_shared_from_this<api> {
    public:
        // Callback types of the Bot API methods
        using result_cb = std::function<void(const error&, const json::value&)>;
        using bool_cb = std::function<void(const error&, bool)>;
        using user_cb = std::function<void(const error&, const user&)>;
        using message_cb = std::function<void(const error&, const message&)>;
        using updates_cb = std::function<void(const error&, const std::vector<update>&)>;
        using callback_query_cb = std::function<void(const error&, const callback_query&)>;
        using inline_query_cb = std::function<void(const error&, const inline_query&)>;
        using file_cb = std::function<void(const error&, const file&)>;
        using string_cb = std::function<void(const error&, const std::string&)>;
        using messages_cb = std::function<void(const error&, const std::vector<message>&)>;
        using chat_cb = std::function<void(const error&, const chat&)>;
        using chat_member_cb = std::function<void(const error&, const chat_member&)>;
        using commands_cb = std::function<void(const error&, const std::vector<bot_command>&)>;
        using message_id_cb = std::function<void(const error&, std::int64_t)>;

        static std::shared_ptr<api> create(asio::any_io_executor executor, std::string token,
            api_options options = {}) {
            return std::shared_ptr<api>(new api(std::move(executor), std::move(token), std::move(options)));
        }

        virtual ~api() = default;

        [[nodiscard]] const std::string& token() const { return token_; }
        [[nodiscard]] const api_options& options() const { return options_; }
        [[nodiscard]] const std::shared_ptr<http_client>& client() const { return client_; }

        // Calls any Bot API method with a JSON object of parameters. The callback receives the "result" member.
        void async_call(const std::string_view method, json::object params, result_cb callback) {
            call_json(method, params.dump(), std::chrono::milliseconds::zero(), std::move(callback));
        }

        void async_call(const std::string_view method, json::object params, std::chrono::milliseconds timeout,
            result_cb callback) {
            call_json(method, params.dump(), timeout, std::move(callback));
        }

        // Calls a method with multipart/form-data (sendDocument, sendPhoto, ... with a local file)
        void async_call_multipart(const std::string_view method, const json::object& params,
            const std::vector<file_upload>& files, result_cb callback) {
            const std::string boundary = "----ashprenger" + detail::hex_encode(detail::random_bytes(16));
            std::string body;
            auto append_field = [&body, &boundary](const std::string_view name, const std::string_view value) {
                body.append("--").append(boundary).append("\r\nContent-Disposition: form-data; name=\"").append(name)
                    .append("\"\r\n\r\n").append(value).append("\r\n");
            };
            for (const auto& [name, value] : params) {
                if (value.is_null()) continue;
                if (value.is_string()) append_field(name, value.as_string());
                else append_field(name, value.dump());
            }
            for (const auto& upload : files) {
                body.append("--").append(boundary).append("\r\nContent-Disposition: form-data; name=\"")
                    .append(upload.field_name).append("\"; filename=\"").append(upload.filename)
                    .append("\"\r\nContent-Type: ").append(upload.content_type).append("\r\n\r\n")
                    .append(upload.data).append("\r\n");
            }
            body.append("--").append(boundary).append("--\r\n");
            call_raw(method, "multipart/form-data; boundary=" + boundary, std::move(body),
                std::chrono::milliseconds::zero(), std::move(callback));
        }

        // ---------------------------------------------------------------- typed methods
        // getMe: the bot itself (id, username, name, capabilities)
        void get_me(user_cb callback) {
            async_call("getMe", {}, [callback = std::move(callback)](const error& err, const json::value& result) {
                deliver<user>(err, result, callback);
            });
        }

        // getUpdates with the long polling timeout plus api_options::polling_grace
        void get_updates(get_updates_options options, updates_cb callback) {
            json::object params;
            params.set("offset", options.offset).set("limit", options.limit).set("timeout", options.timeout_seconds);
            if (!options.allowed_updates.empty()) params.set("allowed_updates", options.allowed_updates);
            const auto timeout = std::chrono::seconds(options.timeout_seconds) + options_.polling_grace;
            call_json("getUpdates", params.dump(), timeout,
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (err) {
                        if (callback) callback(err, {});
                        return;
                    }
                    try {
                        std::vector<update> updates;
                        if (result.is_array()) {
                            updates.reserve(result.size());
                            for (const auto& item : result)
                                if (item.is_object()) updates.push_back(update::from_json(item));
                        }
                        if (callback) callback({}, updates);
                    } catch (const std::exception& exception) {
                        if (callback) callback(invalid_response_error(exception.what()), {});
                    }
                });
        }

        // Short form of get_updates(options): offset and timeout in seconds
        void get_updates(const std::int64_t offset, const int timeout_seconds, updates_cb callback) {
            get_updates_options options;
            options.offset = offset;
            options.timeout_seconds = timeout_seconds;
            get_updates(std::move(options), std::move(callback));
        }

        // sendMessage to a numeric chat id or to @username/channel name; the text is forwarded as is
        void send_message(const std::int64_t chat_id, std::string text, send_options options = {},
            message_cb callback = {}) {
            send_message_impl(json::value(chat_id), std::move(text), options, std::move(callback));
        }

        void send_message(const std::string_view chat_id, std::string text, send_options options = {},
            message_cb callback = {}) {
            send_message_impl(json::value(std::string(chat_id)), std::move(text), options, std::move(callback));
        }

        void send_message(const std::int64_t chat_id, std::string text, message_cb callback) {
            send_message_impl(json::value(chat_id), std::move(text), {}, std::move(callback));
        }

        void send_message(const std::string_view chat_id, std::string text, message_cb callback) {
            send_message_impl(json::value(std::string(chat_id)), std::move(text), {}, std::move(callback));
        }

        // editMessageText: replaces the text of a message sent by the bot (or an inline message)
        void edit_message_text(const std::int64_t chat_id, const std::int64_t message_id, std::string text,
            send_options options = {}, result_cb callback = {}) {
            edit_message_text_impl(json::value(chat_id), message_id, std::move(text), options, std::move(callback));
        }

        void edit_message_text(const std::string_view chat_id, const std::int64_t message_id, std::string text,
            send_options options = {}, result_cb callback = {}) {
            edit_message_text_impl(json::value(std::string(chat_id)), message_id, std::move(text), options,
                std::move(callback));
        }

        // deleteMessage: removes a message (allowed for own messages and admins in groups)
        void delete_message(const std::int64_t chat_id, const std::int64_t message_id, bool_cb callback = {}) {
            json::object params;
            params.set("chat_id", chat_id).set("message_id", message_id);
            async_call("deleteMessage", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (callback) callback(err, !err && (!result.is_boolean() || result.as_bool()));
                });
        }

        // sendChatAction: shows "typing", "upload_photo", ... to the user for a few seconds
        void send_chat_action(const std::int64_t chat_id, const std::string_view action, bool_cb callback = {}) {
            json::object params;
            params.set("chat_id", chat_id).set("action", std::string(action));
            async_call("sendChatAction", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (callback) callback(err, !err && (!result.is_boolean() || result.as_bool()));
                });
        }

        // answerCallbackQuery: stops the progress indicator of an inline button and optionally shows a toast/alert
        void answer_callback_query(const std::string_view callback_query_id, std::string text = {},
            const bool show_alert = false, const std::string_view url = {}, const int cache_time = 0,
            bool_cb callback = {}) {
            json::object params;
            params.set("callback_query_id", std::string(callback_query_id));
            if (!text.empty()) params.set("text", std::move(text));
            if (show_alert) params.set("show_alert", true);
            if (!url.empty()) params.set("url", std::string(url));
            if (cache_time > 0) params.set("cache_time", cache_time);
            async_call("answerCallbackQuery", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (callback) callback(err, !err && (!result.is_boolean() || result.as_bool()));
                });
        }

        // answerInlineQuery: the list of InlineQueryResult objects for an inline query
        void answer_inline_query(const std::string_view inline_query_id, json::array results,
            const int cache_time = 0, const bool is_personal = false, std::string next_offset = {},
            result_cb callback = {}) {
            json::object params;
            params.set("inline_query_id", std::string(inline_query_id)).set("results", std::move(results));
            if (cache_time > 0) params.set("cache_time", cache_time);
            if (is_personal) params.set("is_personal", true);
            if (!next_offset.empty()) params.set("next_offset", std::move(next_offset));
            async_call("answerInlineQuery", std::move(params), std::move(callback));
        }

        // Answers a query of a Mini App that sent its result through Telegram.WebApp.sendData / answerWebAppQuery.
        // result is an InlineQueryResult object (e.g. {"type":"article","id":"1","title":...,"input_message_content":...})
        void answer_web_app_query(const std::string_view web_app_query_id, json::value result, string_cb callback) {
            json::object params;
            params.set("web_app_query_id", std::string(web_app_query_id)).set("result", std::move(result));
            async_call("answerWebAppQuery", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& response) {
                    if (err) {
                        if (callback) callback(err, {});
                        return;
                    }
                    try {
                        if (response.is_object()) {
                            if (callback) callback({}, detail::string_or(response, "inline_message_id"));
                        } else if (callback) callback({}, {});
                    } catch (const std::exception& exception) {
                        if (callback) callback(invalid_response_error(exception.what()), {});
                    }
                });
        }

        // setWebhook: Telegram POSTs updates to url; secret_token is echoed in X-Telegram-Bot-Api-Secret-Token
        void set_webhook(const std::string_view url, const std::string_view secret_token = {},
            const std::vector<std::string>& allowed_updates = {}, const bool drop_pending_updates = false,
            bool_cb callback = {}) {
            json::object params;
            params.set("url", std::string(url));
            if (!secret_token.empty()) params.set("secret_token", std::string(secret_token));
            if (!allowed_updates.empty()) params.set("allowed_updates", allowed_updates);
            if (drop_pending_updates) params.set("drop_pending_updates", true);
            async_call("setWebhook", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (callback) callback(err, !err && (!result.is_boolean() || result.as_bool()));
                });
        }

        // deleteWebhook: switches back to long polling; drop_pending_updates discards queued updates
        void delete_webhook(const bool drop_pending_updates = false, bool_cb callback = {}) {
            json::object params;
            if (drop_pending_updates) params.set("drop_pending_updates", true);
            async_call("deleteWebhook", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (callback) callback(err, !err && (!result.is_boolean() || result.as_bool()));
                });
        }

        // setChatMenuButton: the menu button of the bot (chat_id empty) or of one private chat
        void set_chat_menu_button(const std::optional<std::int64_t> chat_id, const json::object& menu_button,
            bool_cb callback = {}) {
            json::object params;
            if (chat_id) params.set("chat_id", *chat_id);
            params.set("menu_button", menu_button);
            async_call("setChatMenuButton", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (callback) callback(err, !err && (!result.is_boolean() || result.as_bool()));
                });
        }

        void set_chat_menu_button(const json::object& menu_button, bool_cb callback = {}) {
            set_chat_menu_button(std::nullopt, menu_button, std::move(callback));
        }

        // getFile: metadata and file_path of a file by its file_id (the path is used by download_file)
        void get_file(const std::string_view file_id, file_cb callback) {
            json::object params;
            params.set("file_id", std::string(file_id));
            async_call("getFile", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    deliver<file>(err, result, callback);
                });
        }

        // sendPhoto/sendDocument by file_id or URL (no upload of bytes)
        void send_photo(const std::int64_t chat_id, const std::string_view photo, std::string caption = {},            send_options options = {}, message_cb callback = {}) {
            send_media("sendPhoto", json::value(chat_id), "photo", std::string(photo), std::move(caption), options,
                std::move(callback));
        }

        void send_photo(const std::string_view chat_id, const std::string_view photo, std::string caption = {},
            send_options options = {}, message_cb callback = {}) {
            send_media("sendPhoto", json::value(std::string(chat_id)), "photo", std::string(photo), std::move(caption),
                options, std::move(callback));
        }

        void send_document(const std::int64_t chat_id, const std::string_view document, std::string caption = {},
            send_options options = {}, message_cb callback = {}) {
            send_media("sendDocument", json::value(chat_id), "document", std::string(document), std::move(caption),
                options, std::move(callback));
        }

        void send_document(const std::string_view chat_id, const std::string_view document, std::string caption = {},
            send_options options = {}, message_cb callback = {}) {
            send_media("sendDocument", json::value(std::string(chat_id)), "document", std::string(document),
                std::move(caption), options, std::move(callback));
        }

        // Uploads the bytes of a photo/document with multipart/form-data (the filename is sent as the filename)
        void send_photo_upload(const std::int64_t chat_id, std::string filename, std::string data,
            std::string caption = {}, send_options options = {}, message_cb callback = {}) {
            send_upload("sendPhoto", json::value(chat_id), "photo", std::move(filename), std::move(data),
                std::move(caption), options, std::move(callback));
        }

        void send_photo_upload(const std::string_view chat_id, std::string filename, std::string data,
            std::string caption = {}, send_options options = {}, message_cb callback = {}) {
            send_upload("sendPhoto", json::value(std::string(chat_id)), "photo", std::move(filename),
                std::move(data), std::move(caption), options, std::move(callback));
        }

        void send_document_upload(const std::int64_t chat_id, std::string filename, std::string data,
            std::string caption = {}, send_options options = {}, message_cb callback = {}) {
            send_upload("sendDocument", json::value(chat_id), "document", std::move(filename), std::move(data),
                std::move(caption), options, std::move(callback));
        }

        void send_document_upload(const std::string_view chat_id, std::string filename, std::string data,
            std::string caption = {}, send_options options = {}, message_cb callback = {}) {
            send_upload("sendDocument", json::value(std::string(chat_id)), "document", std::move(filename),
                std::move(data), std::move(caption), options, std::move(callback));
        }

        // ---------------------------------------------------------------- named arguments (args.hpp) and new methods
        // Designated-initializer overloads mirror the plain methods; unknown extra fields pass through in args.extra
        void send_message(const send_message_args& args, message_cb callback = {}) {
            send_options options;
            options.parse_mode = args.parse_mode.empty() ? std::optional<std::string> {} : std::optional<std::string> {args.parse_mode};
            options.disable_notification = args.disable_notification ? std::optional<bool> {true} : std::nullopt;
            options.protect_content = args.protect_content ? std::optional<bool> {true} : std::nullopt;
            options.disable_web_page_preview = args.disable_web_page_preview ? std::optional<bool> {true} : std::nullopt;
            options.reply_to_message_id = args.reply_to_message_id;
            options.allow_sending_without_reply = args.allow_sending_without_reply ? std::optional<bool> {true} : std::nullopt;
            options.message_thread_id = args.message_thread_id;
            options.reply_markup = args.reply_markup;
            options.extra = args.extra;
            send_message_impl(chat_ref_value(args.chat_id), args.text, options, std::move(callback));
        }

        void edit_message_text(const edit_message_text_args& args, result_cb callback = {}) {
            send_options options;
            options.parse_mode = args.parse_mode.empty() ? std::optional<std::string> {} : std::optional<std::string> {args.parse_mode};
            options.reply_markup = args.reply_markup;
            options.disable_web_page_preview = args.disable_web_page_preview ? std::optional<bool> {true} : std::nullopt;
            options.extra = args.extra;
            edit_message_text_impl(chat_ref_value(args.chat_id), args.message_id, args.text, options, std::move(callback));
        }

        void delete_message(const std::string_view chat_id, const std::int64_t message_id, bool_cb callback = {}) {
            delete_message_impl(json::value(std::string(chat_id)), message_id, std::move(callback));
        }

        void delete_message(const delete_message_args& args, bool_cb callback = {}) {
            delete_message_impl(chat_ref_value(args.chat_id), args.message_id, std::move(callback));
        }

        void send_chat_action(const std::string_view chat_id, const std::string_view action, bool_cb callback = {}) {
            send_chat_action_impl(json::value(std::string(chat_id)), std::string(action), std::move(callback));
        }

        void send_chat_action(const send_chat_action_args& args, bool_cb callback = {}) {
            send_chat_action_impl(chat_ref_value(args.chat_id), args.action, std::move(callback));
        }

        void answer_callback_query(const answer_callback_query_args& args, bool_cb callback = {}) {
            answer_callback_query(args.callback_query_id, args.text, args.show_alert, args.url, args.cache_time,
                std::move(callback));
        }

        void answer_inline_query(const answer_inline_query_args& args, result_cb callback = {}) {
            answer_inline_query(args.inline_query_id, args.results, args.cache_time, args.is_personal,
                args.next_offset, std::move(callback));
        }

        void set_webhook(const set_webhook_args& args, bool_cb callback = {}) {
            json::object params;
            params.set("url", args.url);
            if (!args.secret_token.empty()) params.set("secret_token", args.secret_token);
            if (!args.allowed_updates.empty()) params.set("allowed_updates", args.allowed_updates);
            if (args.drop_pending_updates) params.set("drop_pending_updates", true);
            for (const auto& [key, value] : args.extra) params.insert_or_assign(key, value);
            async_call("setWebhook", std::move(params), bool_callback(std::move(callback)));
        }

        void set_chat_menu_button(const set_chat_menu_button_args& args, bool_cb callback = {}) {
            set_chat_menu_button(args.chat_id, args.menu_button, std::move(callback));
        }

        void copy_message(const copy_message_args& args, message_id_cb callback = {}) {
            json::object params;
            params.set("chat_id", chat_ref_value(args.chat_id))
                .set("from_chat_id", chat_ref_value(args.from_chat_id)).set("message_id", args.message_id);
            if (!args.caption.empty()) params.set("caption", args.caption);
            if (!args.parse_mode.empty()) params.set("parse_mode", args.parse_mode);
            if (args.reply_to_message_id) params.set("reply_to_message_id", *args.reply_to_message_id);
            if (args.reply_markup) params.set("reply_markup", *args.reply_markup);
            if (args.disable_notification) params.set("disable_notification", true);
            if (args.protect_content) params.set("protect_content", true);
            for (const auto& [key, value] : args.extra) params.insert_or_assign(key, value);
            async_call("copyMessage", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (!callback) return;
                    if (err) {
                        callback(err, 0);
                        return;
                    }
                    callback({}, result.is_object() ? detail::int_or(result, "message_id") : 0);
                });
        }

        // sendMediaGroup: several photos/videos/documents as one album (media items refer to file_id/URL)
        void send_media_group(const send_media_group_args& args, messages_cb callback = {}) {
            json::array media;
            for (const auto& item : args.media) media.push_back(item.to_json());
            json::object params;
            params.set("chat_id", chat_ref_value(args.chat_id)).set("media", std::move(media));
            if (args.reply_to_message_id) params.set("reply_to_message_id", *args.reply_to_message_id);
            if (args.message_thread_id) params.set("message_thread_id", *args.message_thread_id);
            if (args.disable_notification) params.set("disable_notification", true);
            if (args.protect_content) params.set("protect_content", true);
            for (const auto& [key, value] : args.extra) params.insert_or_assign(key, value);
            async_call("sendMediaGroup", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (!callback) return;
                    if (err) {
                        callback(err, {});
                        return;
                    }
                    try {
                        std::vector<message> messages;
                        if (result.is_array())
                            for (const auto& item : result)
                                if (item.is_object()) messages.push_back(message::from_json(item));
                        callback({}, messages);
                    } catch (const std::exception& exception) {
                        callback(invalid_response_error(exception.what()), {});
                    }
                });
        }

        // setMyCommands/getMyCommands: the command menu shown in Telegram (optionally per language/scope)
        void set_my_commands(const std::vector<bot_command>& commands, std::string language_code = {},            std::optional<json::object> scope = {}, bool_cb callback = {}) {
            json::array list;
            for (const auto& command : commands) list.push_back(command.to_json());
            json::object params;
            params.set("commands", std::move(list));
            if (!language_code.empty()) params.set("language_code", std::move(language_code));
            if (scope) params.set("scope", std::move(*scope));
            async_call("setMyCommands", std::move(params), bool_callback(std::move(callback)));
        }

        void set_my_commands(const set_my_commands_args& args, bool_cb callback = {}) {
            set_my_commands(args.commands, args.language_code, args.scope, std::move(callback));
        }

        void set_my_commands(
            const std::initializer_list<std::pair<std::string_view, std::string_view>> commands,
            const std::string& language_code = {}, bool_cb callback = {}) {
            std::vector<bot_command> list;
            list.reserve(commands.size());
            for (const auto& [command, description] : commands)
                list.push_back(bot_command {std::string(command), std::string(description)});
            set_my_commands(list, language_code, std::nullopt, std::move(callback));
        }

        void get_my_commands(commands_cb callback, std::string language_code = {},
            std::optional<json::object> scope = {}) {
            json::object params;
            if (!language_code.empty()) params.set("language_code", std::move(language_code));
            if (scope) params.set("scope", std::move(*scope));
            async_call("getMyCommands", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    if (!callback) return;
                    if (err) {
                        callback(err, {});
                        return;
                    }
                    try {
                        std::vector<bot_command> commands;
                        if (result.is_array())
                            for (const auto& item : result)
                                if (item.is_object()) commands.push_back(bot_command::from_json(item));
                        callback({}, commands);
                    } catch (const std::exception& exception) {
                        callback(invalid_response_error(exception.what()), {});
                    }
                });
        }

        // getChat: current information about a chat; getChatMember: status of one user in the chat
        void get_chat(const chat_ref& ref, chat_cb callback) {
            json::object params;
            params.set("chat_id", chat_ref_value(ref));
            async_call("getChat", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    deliver<chat>(err, result, callback);
                });
        }

        void get_chat(const get_chat_args& args, chat_cb callback) { get_chat(args.chat_id, std::move(callback)); }

        void get_chat_member(const chat_ref& ref, const std::int64_t user_id, chat_member_cb callback) {
            json::object params;
            params.set("chat_id", chat_ref_value(ref)).set("user_id", user_id);
            async_call("getChatMember", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    deliver<chat_member>(err, result, callback);
                });
        }

        void get_chat_member(const get_chat_member_args& args, chat_member_cb callback) {
            get_chat_member(args.chat_id, args.user_id, std::move(callback));
        }

        // banChatMember/unbanChatMember/pinChatMessage/unpinChatMessage: chat moderation
        void ban_chat_member(const chat_ref& ref, const std::int64_t user_id,            const std::optional<std::int64_t> until_date = {}, const bool revoke_messages = false,
            bool_cb callback = {}) {
            json::object params;
            params.set("chat_id", chat_ref_value(ref)).set("user_id", user_id);
            if (until_date) params.set("until_date", *until_date);
            if (revoke_messages) params.set("revoke_messages", true);
            async_call("banChatMember", std::move(params), bool_callback(std::move(callback)));
        }

        void ban_chat_member(const ban_chat_member_args& args, bool_cb callback = {}) {
            ban_chat_member(args.chat_id, args.user_id, args.until_date, args.revoke_messages, std::move(callback));
        }

        void unban_chat_member(const chat_ref& ref, const std::int64_t user_id,
            const bool only_if_banned = false, bool_cb callback = {}) {
            json::object params;
            params.set("chat_id", chat_ref_value(ref)).set("user_id", user_id);
            if (only_if_banned) params.set("only_if_banned", true);
            async_call("unbanChatMember", std::move(params), bool_callback(std::move(callback)));
        }

        void pin_chat_message(const chat_ref& ref, const std::int64_t message_id,
            const bool disable_notification = false, bool_cb callback = {}) {
            json::object params;
            params.set("chat_id", chat_ref_value(ref)).set("message_id", message_id);
            if (disable_notification) params.set("disable_notification", true);
            async_call("pinChatMessage", std::move(params), bool_callback(std::move(callback)));
        }

        void pin_chat_message(const pin_chat_message_args& args, bool_cb callback = {}) {
            pin_chat_message(args.chat_id, args.message_id, args.disable_notification, std::move(callback));
        }

        void unpin_chat_message(const chat_ref& ref, const std::optional<std::int64_t> message_id = {},
            bool_cb callback = {}) {
            json::object params;
            params.set("chat_id", chat_ref_value(ref));
            if (message_id) params.set("message_id", *message_id);
            async_call("unpinChatMessage", std::move(params), bool_callback(std::move(callback)));
        }

        // File uploads from file_source (local files are read in a background worker, not on the io_context thread);
        // there are caption/options overloads and short forms with the callback as the third argument
        void send_photo(const std::int64_t chat_id, file_source source, std::string caption = {},
            send_options options = {}, message_cb callback = {}) {
            send_upload_source("sendPhoto", json::value(chat_id), "photo", std::move(source), std::move(caption),
                std::move(options), std::move(callback));
        }

        void send_photo(const std::string_view chat_id, file_source source, std::string caption = {},
            send_options options = {}, message_cb callback = {}) {
            send_upload_source("sendPhoto", json::value(std::string(chat_id)), "photo", std::move(source),
                std::move(caption), std::move(options), std::move(callback));
        }

        void send_document(const std::int64_t chat_id, file_source source, std::string caption = {},
            send_options options = {}, message_cb callback = {}) {
            send_upload_source("sendDocument", json::value(chat_id), "document", std::move(source),
                std::move(caption), std::move(options), std::move(callback));
        }

        void send_document(const std::string_view chat_id, file_source source, std::string caption = {},
            send_options options = {}, message_cb callback = {}) {
            send_upload_source("sendDocument", json::value(std::string(chat_id)), "document", std::move(source),
                std::move(caption), std::move(options), std::move(callback));
        }

        void send_photo(const std::int64_t chat_id, file_source source, message_cb callback) {
            send_photo(chat_id, std::move(source), {}, {}, std::move(callback));
        }

        void send_photo(const std::string_view chat_id, file_source source, message_cb callback) {
            send_photo(chat_id, std::move(source), {}, {}, std::move(callback));
        }

        void send_document(const std::int64_t chat_id, file_source source, message_cb callback) {
            send_document(chat_id, std::move(source), {}, {}, std::move(callback));
        }

        void send_document(const std::string_view chat_id, file_source source, message_cb callback) {
            send_document(chat_id, std::move(source), {}, {}, std::move(callback));
        }

        void send_photo(const send_photo_args& args, message_cb callback = {}) {
            send_options options;
            options.parse_mode = args.parse_mode.empty() ? std::optional<std::string> {} : std::optional<std::string> {args.parse_mode};
            options.disable_notification = args.disable_notification ? std::optional<bool> {true} : std::nullopt;
            options.protect_content = args.protect_content ? std::optional<bool> {true} : std::nullopt;
            options.reply_to_message_id = args.reply_to_message_id;
            options.message_thread_id = args.message_thread_id;
            options.reply_markup = args.reply_markup;
            options.extra = args.extra;
            if (std::holds_alternative<std::string>(args.media)) {
                send_media("sendPhoto", chat_ref_value(args.chat_id), "photo", std::get<std::string>(args.media),
                    args.caption, options, std::move(callback));
            } else {
                send_upload_source("sendPhoto", chat_ref_value(args.chat_id), "photo",
                    std::get<file_source>(args.media), args.caption, std::move(options), std::move(callback));
            }
        }

        void send_document(const send_document_args& args, message_cb callback = {}) {
            send_options options;
            options.parse_mode = args.parse_mode.empty() ? std::optional<std::string> {} : std::optional<std::string> {args.parse_mode};
            options.disable_notification = args.disable_notification ? std::optional<bool> {true} : std::nullopt;
            options.protect_content = args.protect_content ? std::optional<bool> {true} : std::nullopt;
            options.reply_to_message_id = args.reply_to_message_id;
            options.message_thread_id = args.message_thread_id;
            options.reply_markup = args.reply_markup;
            options.extra = args.extra;
            if (std::holds_alternative<std::string>(args.media)) {
                send_media("sendDocument", chat_ref_value(args.chat_id), "document",
                    std::get<std::string>(args.media), args.caption, options, std::move(callback));
            } else {
                send_upload_source("sendDocument", chat_ref_value(args.chat_id), "document",
                    std::get<file_source>(args.media), args.caption, std::move(options), std::move(callback));
            }
        }

        // Sends a media group with local files (multipart attach://file0, attach://file1, ...) and/or file_id/URLs;
        // files from disk are read in the background worker, memory files are sent at once
        void send_media_group_upload(const chat_ref& chat_id, std::vector<upload_media> media,
            const std::optional<std::int64_t> reply_to_message_id = {}, const bool disable_notification = false,
            messages_cb callback = {}) {
            auto self = shared_from_this();
            auto media_ptr = std::make_shared<std::vector<upload_media>>(std::move(media));
            const auto chat_json = chat_ref_value(chat_id);
            bool needs_read = false;
            for (const auto& item : *media_ptr)
                if (std::holds_alternative<file_source>(item.media) &&
                    std::get<file_source>(item.media).from_file())
                    needs_read = true;
            if (!needs_read) {
                try {
                    auto [params, files] = build_media_group_upload(*media_ptr, chat_json, reply_to_message_id,
                        disable_notification);
                    async_call_multipart("sendMediaGroup", params, files,
                        [callback = std::move(callback)](const error& err, const json::value& result) {
                            deliver_messages(err, result, callback);
                        });
                } catch (const std::exception& exception) {
                    error err;
                    err.code = make_error_code(errc::file_error);
                    err.description = exception.what();
                    asio::post(client_->get_executor(), [callback = std::move(callback), err]() mutable {
                        if (callback) callback(err, {});
                    });
                }
                return;
            }
            asio::post(file_pool(), [self, media_ptr, chat_json, reply_to_message_id, disable_notification,
                            callback = std::move(callback)]() mutable {
                json::object params;
                std::vector<file_upload> files;
                error err;
                bool failed = false;
                try {
                    auto prepared = self->build_media_group_upload(*media_ptr, chat_json, reply_to_message_id,
                        disable_notification);
                    params = std::move(prepared.first);
                    files = std::move(prepared.second);
                } catch (const std::exception& exception) {
                    failed = true;
                    err.code = make_error_code(errc::file_error);
                    err.description = exception.what();
                }
                asio::post(self->client_->get_executor(),
                    [self, params = std::move(params), files = std::move(files), failed, err,
                        callback = std::move(callback)]() mutable {
                        if (failed) {
                            if (callback) callback(err, {});
                            return;
                        }
                        self->async_call_multipart("sendMediaGroup", params, files,
                            [callback = std::move(callback)](const error& call_err, const json::value& result) mutable {
                                deliver_messages(call_err, result, callback);
                            });
                    });
            });
        }

        // Downloads a file by its file_path (from get_file): GET /file/bot<token>/<file_path>
        void download_file(const std::string_view file_path, string_cb callback) {
            if (token_.empty()) {
                auto self = shared_from_this();
                asio::post(client_->get_executor(), [self, callback = std::move(callback)]() mutable {
                    if (callback) callback(error::from_code(make_error_code(errc::empty_token)), {});
                });
                return;
            }
            http_client_request request;
            request.method = "GET";
            request.path = "/file/bot" + token_ + "/" + std::string(file_path);
            request.timeout = options_.request_timeout;
            client_->async_request(std::move(request),
                [callback = std::move(callback)](const error_code& ec, const http_client_response& response) mutable {
                    if (!callback) return;
                    if (ec) {
                        callback(error::from_code(ec), {});
                        return;
                    }
                    if (response.status < 200 || response.status >= 300) {
                        error err;
                        err.code = make_error_code(errc::http_error);
                        err.api_code = response.status;
                        err.description = "HTTP " + std::to_string(response.status);
                        callback(err, {});
                        return;
                    }
                    callback({}, response.body);
                });
        }

        // Downloads a file and writes it to destination; a write error is reported as errc::file_error
        void download_file_to_path(const std::string_view file_path, std::filesystem::path destination,            bool_cb callback = {}) {
            download_file(file_path, [destination = std::move(destination), callback = std::move(callback)](
                                         const error& err, const std::string& data) {
                if (err) {
                    if (callback) callback(err, false);
                    return;
                }
                std::ofstream output(destination, std::ios::binary);
                if (!output) {
                    error file_err;
                    file_err.code = make_error_code(errc::file_error);
                    file_err.description = "Cannot write the file: " + destination.string();
                    if (callback) callback(file_err, false);
                    return;
                }
                output.write(data.data(), static_cast<std::streamsize>(data.size()));
                output.flush();
                output.close();
                if (!output) {
                    error file_err;
                    file_err.code = make_error_code(errc::file_error);
                    file_err.description = "Cannot write the file: " + destination.string();
                    if (callback) callback(file_err, false);
                    return;
                }
                if (callback) callback({}, true);
            });
        }

        // getFile + download_file in one call; the bytes are passed to the callback
        void download_file_by_id(const std::string_view file_id, string_cb callback) {
            get_file(file_id, [this, self = shared_from_this(), callback = std::move(callback)](
                                  const error& err, const file& info) {
                if (err || !info.file_path) {
                    error result = err;
                    if (!err) {
                        result.code = make_error_code(errc::api_error);
                        result.description = "The file has no file_path";
                    }
                    if (callback) callback(result, {});
                    return;
                }
                download_file(*info.file_path, std::move(callback));
            });
        }

    private:
        api(asio::any_io_executor executor, std::string token, api_options options)
            : executor_(std::move(executor)), token_(std::move(token)), options_(std::move(options)) {
            http_client_options client_options;
            client_options.base_url = options_.base_url;
            client_options.tls = options_.tls;
            client_options.connect_timeout = options_.connect_timeout;
            client_options.request_timeout = options_.request_timeout;
            client_options.max_connections = options_.max_connections;
            client_options.keep_alive = options_.keep_alive;
            client_options.max_response_size = options_.max_response_size;
            client_ = http_client::create(executor_, std::move(client_options));
        }

        // Builds errc::invalid_response for a malformed Bot API answer
        static error invalid_response_error(std::string description) {
            error result;
            result.code = make_error_code(errc::invalid_response);
            result.description = std::move(description);
            return result;
        }

        // Parses T::from_json(result) and passes either the value or an invalid_response error to the callback
        template <typename T, typename Callback>
        static void deliver(const error& err, const json::value& result, Callback& callback) {
            if (!callback) return;
            if (err) {
                callback(err, T {});
                return;
            }
            try {
                callback({}, T::from_json(result));
            } catch (const std::exception& exception) {
                callback(invalid_response_error(exception.what()), T {});
            }
        }

        // Copies the set send_options fields into the request; options.extra overwrites them afterwards
        static void apply_send_options(json::object& params, const send_options& options) {            if (options.parse_mode) params.set("parse_mode", *options.parse_mode);
            if (options.disable_notification) params.set("disable_notification", *options.disable_notification);
            if (options.protect_content) params.set("protect_content", *options.protect_content);
            if (options.disable_web_page_preview)
                params.set("disable_web_page_preview", *options.disable_web_page_preview);
            if (options.reply_to_message_id) params.set("reply_to_message_id", *options.reply_to_message_id);
            if (options.allow_sending_without_reply)
                params.set("allow_sending_without_reply", *options.allow_sending_without_reply);
            if (options.message_thread_id) params.set("message_thread_id", *options.message_thread_id);
            if (options.reply_markup) params.set("reply_markup", *options.reply_markup);
            for (const auto& [key, value] : options.extra) params.insert_or_assign(key, value);
        }

        // Adapts a bool callback to the generic {"result": true} answer of the Bot API
        static result_cb bool_callback(bool_cb callback) {            return [callback = std::move(callback)](const error& err, const json::value& result) {
                if (callback) callback(err, !err && (!result.is_boolean() || result.as_bool()));
            };
        }

        // The single background worker that reads local files for uploads
        static asio::thread_pool& file_pool() {            static asio::thread_pool pool(1);
            return pool;
        }

        static void post_bool_error(const std::shared_ptr<api>& self, bool_cb callback, const error_code& ec) {
            asio::post(self->client_->get_executor(), [callback = std::move(callback), ec]() mutable {
                if (callback) callback(error::from_code(ec), false);
            });
        }

        void delete_message_impl(json::value chat_id, std::int64_t message_id, bool_cb callback) {
            json::object params;
            params.set("chat_id", std::move(chat_id)).set("message_id", message_id);
            async_call("deleteMessage", std::move(params), bool_callback(std::move(callback)));
        }

        void send_chat_action_impl(json::value chat_id, std::string action, bool_cb callback) {
            json::object params;
            params.set("chat_id", std::move(chat_id)).set("action", std::move(action));
            async_call("sendChatAction", std::move(params), bool_callback(std::move(callback)));
        }

        // Reads a file_source (in file_pool() for local files) and sends it as multipart/form-data
        void send_upload_source(const std::string_view method, json::value chat_id, const std::string_view media_field,            file_source source, std::string caption, send_options options, message_cb callback) {
            if (!source.path) {
                send_upload_data(method, std::move(chat_id), media_field, std::move(source.filename),
                    std::move(source.content_type), std::move(source.data), std::move(caption), options,
                    std::move(callback));
                return;
            }
            auto self = shared_from_this();
            auto source_ptr = std::make_shared<file_source>(std::move(source));
            auto options_ptr = std::make_shared<send_options>(std::move(options));
            auto callback_ptr = std::make_shared<message_cb>(std::move(callback));
            std::string method_copy(method);
            std::string field_copy(media_field);
            asio::post(file_pool(), [self, source_ptr, options_ptr, callback_ptr, method_copy, field_copy,
                             chat_id = std::move(chat_id), caption = std::move(caption)]() mutable {
                std::string data;
                error err;
                bool failed = false;
                try {
                    data = source_ptr->read();
                } catch (const std::exception& exception) {
                    failed = true;
                    err.code = make_error_code(errc::file_error);
                    err.description = exception.what();
                }
                const auto filename = source_ptr->filename;
                const auto content_type = source_ptr->content_type;
                asio::post(self->client_->get_executor(),
                    [self, options_ptr, callback_ptr, method_copy, field_copy, chat_id = std::move(chat_id),
                        caption = std::move(caption), filename, content_type, data = std::move(data), failed, err]() mutable {
                        if (failed) {
                            if (callback_ptr && *callback_ptr) (*callback_ptr)(err, message {});
                            return;
                        }
                        self->send_upload_data(method_copy, std::move(chat_id), field_copy, filename, content_type,
                            std::move(data), std::move(caption), *options_ptr,
                            callback_ptr ? std::move(*callback_ptr) : message_cb {});
                    });
            });
        }

        // Builds the multipart request with one file part and delivers the resulting message
        void send_upload_data(const std::string_view method, json::value chat_id, const std::string_view media_field,            std::string filename, std::string content_type, std::string data, std::string caption,
            const send_options& options, message_cb callback) {
            json::object params;
            params.set("chat_id", std::move(chat_id));
            if (!caption.empty()) params.set("caption", std::move(caption));
            apply_send_options(params, options);
            std::vector<file_upload> files;
            file_upload upload;
            upload.field_name = std::string(media_field);
            upload.filename = std::move(filename);
            upload.content_type = std::move(content_type);
            upload.data = std::move(data);
            files.push_back(std::move(upload));
            async_call_multipart(method, params, files,
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    deliver<message>(err, result, callback);
                });
        }

        // Parses an array of message objects (sendMediaGroup result)
        static void deliver_messages(const error& err, const json::value& result, const messages_cb& callback) {            if (!callback) return;
            if (err) {
                callback(err, {});
                return;
            }
            try {
                std::vector<message> messages;
                if (result.is_array())
                    for (const auto& item : result)
                        if (item.is_object()) messages.push_back(message::from_json(item));
                callback({}, messages);
            } catch (const std::exception& exception) {
                error result_err;
                result_err.code = make_error_code(errc::invalid_response);
                result_err.description = exception.what();
                callback(result_err, {});
            }
        }

        // Builds the media array of sendMediaGroup and the attached file parts (attach://fileN)
        static std::pair<json::object, std::vector<file_upload>> build_media_group_upload(            const std::vector<upload_media>& media, const json::value& chat_id,
            const std::optional<std::int64_t> reply_to_message_id, const bool disable_notification) {
            json::array items;
            std::vector<file_upload> files;
            for (std::size_t i = 0; i < media.size(); ++i) {
                const auto& item = media[i];
                json::object entry;
                entry.set("type", item.type);
                if (std::holds_alternative<std::string>(item.media)) {
                    entry.set("media", std::get<std::string>(item.media));
                } else {
                    const auto& source = std::get<file_source>(item.media);
                    const std::string field = "file" + std::to_string(i);
                    file_upload upload;
                    upload.field_name = field;
                    upload.filename = source.filename;
                    upload.content_type = source.content_type;
                    upload.data = source.read();
                    files.push_back(std::move(upload));
                    entry.set("media", "attach://" + field);
                }
                if (!item.caption.empty()) entry.set("caption", item.caption);
                if (!item.parse_mode.empty()) entry.set("parse_mode", item.parse_mode);
                if (item.has_spoiler) entry.set("has_spoiler", true);
                items.push_back(std::move(entry));
            }
            json::object params;
            params.set("chat_id", chat_id).set("media", std::move(items));
            if (reply_to_message_id) params.set("reply_to_message_id", *reply_to_message_id);
            if (disable_notification) params.set("disable_notification", true);
            return {std::move(params), std::move(files)};
        }

        // Sends a JSON POST /bot<token>/<method>
        void call_json(const std::string_view method, std::string body, const std::chrono::milliseconds timeout,            result_cb callback) {
            call_raw(method, "application/json", std::move(body), timeout, std::move(callback));
        }

        // The transport core of every Bot API call: checks the token, sends POST /bot<token>/<method> and decodes
        // either {"ok":true,"result":...} or a Bot API/HTTP error into telegram::error
        void call_raw(const std::string_view method, std::string content_type, std::string body,            const std::chrono::milliseconds timeout, result_cb callback) {
            if (token_.empty()) {
                auto self = shared_from_this();
                asio::post(executor_, [self, callback = std::move(callback)]() mutable {
                    if (callback) callback(error::from_code(make_error_code(errc::empty_token)), {});
                });
                return;
            }
            http_client_request request;
            request.method = "POST";
            request.path = "/bot" + token_ + "/" + std::string(method);
            request.content_type = std::move(content_type);
            request.body = std::move(body);
            request.timeout = timeout;
            client_->async_request(std::move(request),
                [callback = std::move(callback)](const error_code& ec, const http_client_response& response) mutable {
                    if (!callback) return;
                    if (ec) {
                        callback(error::from_code(ec), {});
                        return;
                    }
                    json::object document;
                    try {
                        document = json::parse(response.body);
                    } catch (const std::exception& exception) {
                        if (response.status < 200 || response.status >= 300) {
                            error result;
                            result.code = make_error_code(errc::http_error);
                            result.api_code = response.status;
                            result.description = "HTTP " + std::to_string(response.status);
                            if (!response.body.empty()) {
                                std::string snippet = response.body.substr(0, 200);
                                result.description.append(": ").append(snippet);
                            }
                            callback(result, {});
                        } else {
                            callback(invalid_response_error(
                                std::string("The body is not JSON: ") + exception.what()), {});
                        }
                        return;
                    }

                    const bool ok = detail::bool_or(document, "ok", false);
                    if (ok && response.status >= 200 && response.status < 300) {
                        if (const auto* result = document.find_value("result")) callback({}, *result);
                        else callback({}, json::value {});
                        return;
                    }

                    const int api_code = static_cast<int>(detail::int_or(document, "error_code",
                        (response.status >= 400 ? response.status : 0)));
                    std::string description = detail::string_or(document, "description");
                    json::value parameters = json::value::empty_object();
                    if (const auto* p = document.find_value("parameters"); p && p->is_object())
                        parameters = *p;

                    if (!ok && (api_code != 0 || !description.empty())) {
                        callback(error::from_api(api_code, description, std::move(parameters)), {});
                        return;
                    }
                    error result;
                    result.code = make_error_code(errc::http_error);
                    result.api_code = response.status;
                    result.description = "HTTP " + std::to_string(response.status) +
                        (description.empty() ? std::string() : ": " + description);
                    callback(result, {});
                });
        }

        // Common implementation of the sendMessage overloads
        void send_message_impl(json::value chat_id, std::string text, const send_options& options,            message_cb callback) {
            json::object params;
            params.set("chat_id", std::move(chat_id)).set("text", std::move(text));
            apply_send_options(params, options);
            async_call("sendMessage", std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    deliver<message>(err, result, callback);
                });
        }

        // editMessageText ignores the send-only options (notifications, replies, threads)
        void edit_message_text_impl(json::value chat_id, const std::int64_t message_id, std::string text,            const send_options& options, result_cb callback) {
            json::object params;
            params.set("chat_id", std::move(chat_id)).set("message_id", message_id).set("text", std::move(text));
            send_options edit_options = options;
            edit_options.reply_to_message_id.reset();
            edit_options.allow_sending_without_reply.reset();
            edit_options.disable_notification.reset();
            edit_options.protect_content.reset();
            edit_options.message_thread_id.reset();
            apply_send_options(params, edit_options);
            async_call("editMessageText", std::move(params), std::move(callback));
        }

        // Common path of sendPhoto/sendDocument with a file_id or URL
        void send_media(const std::string_view method, json::value chat_id, const std::string_view media_field,            std::string media, std::string caption, const send_options& options, message_cb callback) {
            json::object params;
            params.set("chat_id", std::move(chat_id)).set(std::string(media_field), std::move(media));
            if (!caption.empty()) params.set("caption", std::move(caption));
            apply_send_options(params, options);
            async_call(method, std::move(params),
                [callback = std::move(callback)](const error& err, const json::value& result) {
                    deliver<message>(err, result, callback);
                });
        }

        void send_upload(const std::string_view method, json::value chat_id, const std::string_view media_field,
            std::string filename, std::string data, std::string caption, const send_options& options,
            message_cb callback) {
            send_upload_data(method, std::move(chat_id), media_field, std::move(filename),
                "application/octet-stream", std::move(data), std::move(caption), options, std::move(callback));
        }

        asio::any_io_executor executor_;
        std::string token_;
        api_options options_;
        std::shared_ptr<http_client> client_;
    };

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_API_HPP
