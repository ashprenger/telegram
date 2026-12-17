// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Optional C++20 coroutine adapter: awaitable methods over the asynchronous api (Boost.Asio co_await).
// Errors are thrown as telegram::error_exception; the callbacks of the core API remain unchanged.
//
// #include <ashprenger/telegram/awaitable.hpp>
// asio::awaitable<void> handler(std::shared_ptr<api> tg, std::int64_t chat) {
//     auto msg = co_await awaitable::api(tg).send_message(chat, "Привет!");
// }

#ifndef ASHPRENGER_TELEGRAM_AWAITABLE_HPP
#define ASHPRENGER_TELEGRAM_AWAITABLE_HPP

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/error_code.hpp>

#include "api.hpp"
#include "args.hpp"
#include "error.hpp"
#include "files.hpp"
#include "http_client.hpp"

namespace ashprenger::telegram::awaitable {

    namespace detail {

        // Shared state between the callback of the core API and the coroutine that awaits the result. Created and
        // touched only on the bridge's strand, so the timer and flags are race-free even on a multi-threaded
        // executor.
        template <typename T>
        struct completion_state {
            explicit completion_state(const asio::any_io_executor& executor) : timer(executor) {}

            asio::steady_timer timer;
            std::optional<T> value;
            error err;
            bool failed {false};
            bool done {false};
        };

        // Runs on the bridge strand: waits for the timer cancellation issued when the callback result arrives.
        template <typename T>
        asio::awaitable<T> wait_for_completion(std::shared_ptr<completion_state<T>> state) {
            if (!state->done) {
                state->timer.expires_at(std::chrono::steady_clock::time_point::max());
                boost::system::error_code ignored;
                co_await state->timer.async_wait(asio::redirect_error(asio::use_awaitable, ignored));
            }
            if (state->failed) throw error_exception(state->err);
            co_return std::move(*state->value);
        }

        // Wraps one callback-based operation into an awaitable<T>. The callback may run on any thread; its result is
        // posted to a local strand that also owns the completion timer, so state transitions and timer operations are
        // serialized and cannot lose a wakeup on a multi-threaded io_context.
        template <typename T, typename Starter>
        asio::awaitable<T> bridge(Starter starter) {
            const auto executor = co_await asio::this_coro::executor;
            const auto strand = asio::make_strand(executor);
            auto state = std::make_shared<completion_state<T>>(strand);
            starter([state, strand](const error& err, T value) mutable {
                asio::post(strand, [state, err, value = std::move(value)]() mutable {
                    if (state->done) return;
                    state->done = true;
                    state->failed = static_cast<bool>(err);
                    state->err = err;
                    state->value.emplace(std::move(value));
                    state->timer.cancel();
                });
            });
            co_return co_await asio::co_spawn(strand, wait_for_completion<T>(state), asio::use_awaitable);
        }

    } // namespace detail

    // Coroutine adapter over telegram::api: every method is an asio::awaitable that returns the typed result or
    // throws telegram::error_exception. The wrapped client must outlive the coroutine.
    class api {
    public:
        // Throws std::invalid_argument when client is null
        explicit api(std::shared_ptr<telegram::api> client) : client_(std::move(client)) {
            if (!client_) throw std::invalid_argument("awaitable::api: client is null");
        }

        // The underlying callback-based client
        [[nodiscard]] const std::shared_ptr<telegram::api>& native() const noexcept { return client_; }

        // Awaitable counterparts of the core and ergonomic api methods (see docs/telegram.md):
        // getMe, generic call/call_multipart, getUpdates, messages, media, webhook, menu, files, copyMessage
        asio::awaitable<user> get_me() const {
            auto client = client_;
            return detail::bridge<user>([client](auto callback) mutable {
                client->get_me([callback = std::move(callback)](const error& err, const user& value) mutable {
                    callback(err, value);
                });
            });
        }

        asio::awaitable<json::value> call(std::string method, json::object params) const {
            auto client = client_;
            return detail::bridge<json::value>(
                [client, method = std::move(method), params = std::move(params)](auto callback) mutable {
                    client->async_call(method, std::move(params),
                        [callback = std::move(callback)](const error& err, const json::value& value) mutable {
                            callback(err, value);
                        });
                });
        }

        asio::awaitable<json::value> call_multipart(std::string method, json::object params,
            std::vector<file_upload> files) const {
            auto client = client_;
            return detail::bridge<json::value>(
                [client, method = std::move(method), params = std::move(params), files = std::move(files)](
                    auto callback) mutable {
                    client->async_call_multipart(method, params, files,
                        [callback = std::move(callback)](const error& err, const json::value& value) mutable {
                            callback(err, value);
                        });
                });
        }

        asio::awaitable<std::vector<update>> get_updates(get_updates_options options = {}) const {
            auto client = client_;
            return detail::bridge<std::vector<update>>(
                [client, options = std::move(options)](auto callback) mutable {
                    client->get_updates(std::move(options),
                        [callback = std::move(callback)](const error& err, const std::vector<update>& value) mutable {
                            callback(err, value);
                        });
                });
        }

        asio::awaitable<message> send_message(const chat_ref& chat, std::string text,
            send_options options = {}) const {
            auto client = client_;
            return detail::bridge<message>([client, chat, text = std::move(text), options = std::move(options)](
                                               auto callback) mutable {
                auto finish = [callback = std::move(callback)](const error& err, const message& value) mutable {
                    callback(err, value);
                };
                if (std::holds_alternative<std::int64_t>(chat))
                    client->send_message(std::get<std::int64_t>(chat), std::move(text), std::move(options),
                        std::move(finish));
                else
                    client->send_message(std::string_view(std::get<std::string>(chat)), std::move(text),
                        std::move(options), std::move(finish));
            });
        }

        asio::awaitable<message> send_message(const send_message_args& args) const {
            auto client = client_;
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
            const chat_ref chat = args.chat_id;
            return send_message(chat, args.text, std::move(options));
        }

        asio::awaitable<message> send_photo(const chat_ref& chat, std::variant<std::string, file_source> media,
            std::string caption = {}, send_options options = {}) const {
            auto client = client_;
            return detail::bridge<message>(
                [client, chat, media = std::move(media), caption = std::move(caption), options = std::move(options)](
                    auto callback) mutable {
                    auto finish = [callback = std::move(callback)](const error& err, const message& value) mutable {
                        callback(err, value);
                    };
                    if (std::holds_alternative<std::string>(media)) {
                        const auto& id = std::get<std::string>(media);
                        if (std::holds_alternative<std::int64_t>(chat))
                            client->send_photo(std::get<std::int64_t>(chat), id, caption, options, std::move(finish));
                        else
                            client->send_photo(std::string_view(std::get<std::string>(chat)), id, caption, options,
                                std::move(finish));
                    } else {
                        auto source = std::get<file_source>(media);
                        if (std::holds_alternative<std::int64_t>(chat))
                            client->send_photo(std::get<std::int64_t>(chat), std::move(source), caption, options,
                                std::move(finish));
                        else
                            client->send_photo(std::string_view(std::get<std::string>(chat)), std::move(source), caption,
                                options, std::move(finish));
                    }
                });
        }

        asio::awaitable<message> send_document(const chat_ref& chat, std::variant<std::string, file_source> media,
            std::string caption = {}, send_options options = {}) const {
            auto client = client_;
            return detail::bridge<message>(
                [client, chat, media = std::move(media), caption = std::move(caption), options = std::move(options)](
                    auto callback) mutable {
                    auto finish = [callback = std::move(callback)](const error& err, const message& value) mutable {
                        callback(err, value);
                    };
                    if (std::holds_alternative<std::string>(media)) {
                        const auto& id = std::get<std::string>(media);
                        if (std::holds_alternative<std::int64_t>(chat))
                            client->send_document(std::get<std::int64_t>(chat), id, caption, options, std::move(finish));
                        else
                            client->send_document(std::string_view(std::get<std::string>(chat)), id, caption, options,
                                std::move(finish));
                    } else {
                        auto source = std::get<file_source>(media);
                        if (std::holds_alternative<std::int64_t>(chat))
                            client->send_document(std::get<std::int64_t>(chat), std::move(source), caption, options,
                                std::move(finish));
                        else
                            client->send_document(std::string_view(std::get<std::string>(chat)), std::move(source),
                                caption, options, std::move(finish));
                    }
                });
        }

        asio::awaitable<json::value> edit_message_text(const edit_message_text_args& args) const {
            auto client = client_;
            send_options options;
            options.parse_mode = args.parse_mode.empty() ? std::optional<std::string> {} : std::optional<std::string> {args.parse_mode};
            options.reply_markup = args.reply_markup;
            options.disable_web_page_preview = args.disable_web_page_preview ? std::optional<bool> {true} : std::nullopt;
            options.extra = args.extra;
            return detail::bridge<json::value>(
                [client, args, options = std::move(options)](auto callback) mutable {
                    auto finish = [callback = std::move(callback)](const error& err, const json::value& value) mutable {
                        callback(err, value);
                    };
                    if (std::holds_alternative<std::int64_t>(args.chat_id))
                        client->edit_message_text(std::get<std::int64_t>(args.chat_id), args.message_id, args.text,
                            options, std::move(finish));
                    else
                        client->edit_message_text(std::string_view(std::get<std::string>(args.chat_id)),
                            args.message_id, args.text, options, std::move(finish));
                });
        }

        asio::awaitable<bool> delete_message(const chat_ref& chat, const std::int64_t message_id) const {
            auto client = client_;
            return detail::bridge<bool>([client, chat, message_id](auto callback) mutable {
                auto finish = [callback = std::move(callback)](const error& err, bool value) mutable {
                    callback(err, value);
                };
                if (std::holds_alternative<std::int64_t>(chat))
                    client->delete_message(std::get<std::int64_t>(chat), message_id, std::move(finish));
                else
                    client->delete_message(std::string_view(std::get<std::string>(chat)), message_id,
                        std::move(finish));
            });
        }

        asio::awaitable<bool> delete_message(const delete_message_args& args) const {
            return delete_message(args.chat_id, args.message_id);
        }

        asio::awaitable<bool> send_chat_action(const chat_ref& chat, const std::string_view action = "typing") const {
            auto client = client_;
            return detail::bridge<bool>([client, chat, action = std::string(action)](auto callback) mutable {
                auto finish = [callback = std::move(callback)](const error& err, bool value) mutable {
                    callback(err, value);
                };
                if (std::holds_alternative<std::int64_t>(chat))
                    client->send_chat_action(std::get<std::int64_t>(chat), action, std::move(finish));
                else
                    client->send_chat_action(std::string_view(std::get<std::string>(chat)), action,
                        std::move(finish));
            });
        }

        asio::awaitable<bool> answer_callback_query(const std::string_view id, std::string text = {},
            const bool show_alert = false) const {
            auto client = client_;
            return detail::bridge<bool>([client, id = std::string(id), text = std::move(text), show_alert](
                                            auto callback) mutable {
                client->answer_callback_query(id, std::move(text), show_alert, {}, 0,
                    [callback = std::move(callback)](const error& err, bool value) mutable {
                        callback(err, value);
                    });
            });
        }

        asio::awaitable<json::value> answer_inline_query(const std::string_view id, json::array results,
            const int cache_time = 0, const bool is_personal = false, std::string next_offset = {}) const {
            auto client = client_;
            return detail::bridge<json::value>([client, id = std::string(id), results = std::move(results), cache_time,
                                                   is_personal, next_offset = std::move(next_offset)](
                                                   auto callback) mutable {
                client->answer_inline_query(id, std::move(results), cache_time, is_personal, std::move(next_offset),
                    [callback = std::move(callback)](const error& err, const json::value& value) mutable {
                        callback(err, value);
                    });
            });
        }

        asio::awaitable<std::string> answer_web_app_query(const std::string_view query_id, json::value result) const {
            auto client = client_;
            return detail::bridge<std::string>(
                [client, id = std::string(query_id), result = std::move(result)](auto callback) mutable {
                    client->answer_web_app_query(id, std::move(result),
                        [callback = std::move(callback)](const error& err, const std::string& value) mutable {
                            callback(err, value);
                        });
                });
        }

        asio::awaitable<bool> set_webhook(const set_webhook_args& args) const {
            auto client = client_;
            return detail::bridge<bool>([client, args](auto callback) mutable {
                client->set_webhook(args, [callback = std::move(callback)](const error& err, bool value) mutable {
                    callback(err, value);
                });
            });
        }

        asio::awaitable<bool> delete_webhook(const bool drop_pending_updates = false) const {
            auto client = client_;
            return detail::bridge<bool>([client, drop_pending_updates](auto callback) mutable {
                client->delete_webhook(drop_pending_updates,
                    [callback = std::move(callback)](const error& err, bool value) mutable {
                        callback(err, value);
                    });
            });
        }

        asio::awaitable<bool> set_chat_menu_button(const std::optional<std::int64_t> chat_id,
            const json::object& menu_button) const {
            auto client = client_;
            return detail::bridge<bool>([client, chat_id, menu_button](auto callback) mutable {
                client->set_chat_menu_button(chat_id, menu_button,
                    [callback = std::move(callback)](const error& err, bool value) mutable {
                        callback(err, value);
                    });
            });
        }

        asio::awaitable<bool> set_my_commands(const std::vector<bot_command>& commands,
            std::string language_code = {}) const {
            auto client = client_;
            return detail::bridge<bool>([client, commands, language_code = std::move(language_code)](
                                            auto callback) mutable {
                client->set_my_commands(commands, std::move(language_code), std::nullopt,
                    [callback = std::move(callback)](const error& err, bool value) mutable {
                        callback(err, value);
                    });
            });
        }

        asio::awaitable<file> get_file(const std::string_view file_id) const {
            auto client = client_;
            return detail::bridge<file>([client, id = std::string(file_id)](auto callback) mutable {
                client->get_file(id, [callback = std::move(callback)](const error& err, const file& value) mutable {
                    callback(err, value);
                });
            });
        }

        asio::awaitable<chat> get_chat(const chat_ref& target) const {
            auto client = client_;
            return detail::bridge<chat>([client, target](auto callback) mutable {
                client->get_chat(target, [callback = std::move(callback)](const error& err, const chat& value) mutable {
                    callback(err, value);
                });
            });
        }

        asio::awaitable<std::string> download_file(const std::string_view file_path) const {
            auto client = client_;
            return detail::bridge<std::string>(
                [client, path = std::string(file_path)](auto callback) mutable {
                    client->download_file(path,
                        [callback = std::move(callback)](const error& err, const std::string& value) mutable {
                            callback(err, value);
                        });
                });
        }

        asio::awaitable<std::int64_t> copy_message(const copy_message_args& args) const {
            auto client = client_;
            return detail::bridge<std::int64_t>(
                [client, args](auto callback) mutable {
                    client->copy_message(args,
                        [callback = std::move(callback)](const error& err, std::int64_t id) mutable {
                            callback(err, id);
                        });
                });
        }

        asio::awaitable<bool> set_mini_app_menu(std::string text, std::string url) const {
            auto client = client_;
            return detail::bridge<bool>([client, text = std::move(text), url = std::move(url)](
                                            auto callback) mutable {
                menu_button_web_app menu {std::move(text), {std::move(url)}};
                client->set_chat_menu_button(menu.to_json(),
                    [callback = std::move(callback)](const error& err, bool value) mutable {
                        callback(err, value);
                    });
            });
        }

    private:
        std::shared_ptr<telegram::api> client_;
    };

    // A tiny helper for co_spawn: reports an uncaught exception to completion instead of terminating the program
    template <typename Function>
    void spawn(boost::asio::any_io_executor executor, Function&& function,
        std::function<void(std::exception_ptr)> completion = {}) {
        boost::asio::co_spawn(executor, std::forward<Function>(function),
            [completion = std::move(completion)](std::exception_ptr error_ptr) {
                if (completion) completion(error_ptr);
            });
    }

} // namespace ashprenger::telegram::awaitable

#endif //ASHPRENGER_TELEGRAM_AWAITABLE_HPP
