// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Optional blocking adapter in the style of tgbot-cpp. It owns an io_context running in a background thread and
// turns asynchronous api/bot operations into blocking calls that return typed values or throw error_exception.
//
// Blocking methods must NOT be called from the io thread of the adapter (for example from a bot handler): they throw
// std::logic_error instead of deadlocking. Handlers of sync::bot still use the async context helpers (ctx.reply, ...).

#ifndef ASHPRENGER_TELEGRAM_SYNC_HPP
#define ASHPRENGER_TELEGRAM_SYNC_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/signal_set.hpp>

#include "api.hpp"
#include "args.hpp"
#include "bot.hpp"
#include "error.hpp"
#include "files.hpp"
#include "http_client.hpp"

namespace ashprenger::telegram::sync {

    namespace detail {

        // Shared execution state kept alive by the io thread itself. The thread captures only this object, never
        // the runtime, so destroying the runtime from its own io thread cannot leave the thread with a dangling
        // `this`: the detached thread finishes io.run() on a still-alive io_context and releases the state.
        struct io_state {
            io_state() : work(asio::make_work_guard(io)) {}
            asio::io_context io;
            asio::executor_work_guard<asio::io_context::executor_type> work;
        };

        // Shared runtime: an io_context with a work guard, the API client, the optional bot router and the io thread
        struct runtime : std::enable_shared_from_this<runtime> {
            runtime(std::string token, api_options options, const bool with_bot)
                : state_(std::make_shared<io_state>()) {
                client = telegram::api::create(state_->io.get_executor(), std::move(token), std::move(options));
                if (with_bot) router = telegram::bot::create(state_->io.get_executor(), client);
                thread = std::thread([state = state_] { state->io.run(); });
            }

            ~runtime() {
                if (!thread.joinable()) return;
                if (std::this_thread::get_id() == thread.get_id()) {
                    state_->work.reset();
                    state_->io.stop();
                    thread.detach();
                    return;
                }
                if (router) {
                    auto router_ptr = router;
                    asio::post(state_->io.get_executor(), [router_ptr] { router_ptr->stop_polling(); });
                }
                state_->work.reset();
                state_->io.stop();
                thread.join();
            }

            runtime(const runtime&) = delete;
            runtime& operator=(const runtime&) = delete;

            // A blocking call from the io thread would deadlock, so it throws std::logic_error instead
            void ensure_not_io_thread(const char* what) const {
                if (thread.joinable() && std::this_thread::get_id() == thread.get_id()) {
                    throw std::logic_error(std::string("telegram::sync::") + what +
                        " cannot be called from the adapter's io thread (would deadlock); "
                        "use ctx.reply()/async api methods inside handlers");
                }
            }

            // Runs function on the io thread and blocks the caller for its result (exceptions are rethrown)
            template <typename Function>
            auto on_io(const char* what, Function&& function) -> std::invoke_result_t<Function> {
                ensure_not_io_thread(what);
                using result_type = std::invoke_result_t<Function>;
                auto promise = std::make_shared<std::promise<result_type>>();
                auto future = promise->get_future();
                auto task = std::make_shared<std::function<result_type()>>(std::forward<Function>(function));
                asio::post(state_->io.get_executor(), [promise, task]() mutable {
                    try {
                        if constexpr (std::is_void_v<result_type>) {
                            (*task)();
                            promise->set_value();
                        } else {
                            promise->set_value((*task)());
                        }
                    } catch (...) {
                        promise->set_exception(std::current_exception());
                    }
                });
                return future.get();
            }

            // Wakes up bot::run() after a stop request or a signal
            void signal_stop() {
                {
                    std::lock_guard lock(stop_mutex);
                    stop_requested = true;
                }
                stop_cv.notify_all();
            }

            // Stops polling and wakes bot::run()
            void request_stop() {
                if (router) router->stop_polling();
                signal_stop();
            }

            std::shared_ptr<io_state> state_;
            std::shared_ptr<telegram::api> client;
            std::shared_ptr<telegram::bot> router;
            std::thread thread;
            std::mutex stop_mutex;
            std::condition_variable stop_cv;
            bool stop_requested {false};
        };

    } // namespace detail

    // Blocking Bot API client with its own io thread; every method returns the typed value or throws error_exception.
    // Blocking calls must not be made from the adapter's io thread (e.g. inside a bot handler).
    class api {
    public:
        // Standalone blocking Bot API client with its own io thread
        explicit api(std::string token, api_options options = {})
            : runtime_(std::make_shared<detail::runtime>(std::move(token), std::move(options), false)) {}

        explicit api(std::shared_ptr<detail::runtime> runtime) : runtime_(std::move(runtime)) {}

        // Timeout of waiting for one blocking call; 0 uses the timeouts of api_options
        void set_timeout(const std::chrono::milliseconds timeout) { timeout_ = timeout; }
        [[nodiscard]] std::chrono::milliseconds timeout() const noexcept { return timeout_; }
        [[nodiscard]] const std::shared_ptr<telegram::api>& native() const noexcept { return runtime_->client; }
        [[nodiscard]] asio::io_context& io_context() const noexcept { return runtime_->state_->io; }

        [[nodiscard]] user get_me() const {
            return wait<user>("api::get_me", [this](auto callback) {
                return runtime_->client->get_me(std::move(callback));
            });
        }

        // The same operations as telegram::api but blocking and throwing error_exception on failure
        [[nodiscard]] json::value call(std::string method, json::object params = {}) const {
            return wait<json::value>("api::call",
                [this, method = std::move(method), params = std::move(params)](auto callback) mutable {
                    return runtime_->client->async_call(method, std::move(params), std::move(callback));
                });
        }

        [[nodiscard]] json::value call_multipart(std::string method, json::object params,
            std::vector<file_upload> files) const {
            return wait<json::value>("api::call_multipart",
                [this, method = std::move(method), params = std::move(params), files = std::move(files)](
                    auto callback) mutable {
                    return runtime_->client->async_call_multipart(method, params, files, std::move(callback));
                });
        }

        [[nodiscard]] std::vector<update> get_updates(get_updates_options options = {}) const {
            return wait<std::vector<update>>("api::get_updates",
                [this, options = std::move(options)](auto callback) mutable {
                    return runtime_->client->get_updates(std::move(options),
                        [callback = std::move(callback)](const error& err, const std::vector<update>& value) mutable {
                            callback(err, value);
                        });
                });
        }

        [[nodiscard]] message send_message(const chat_ref& chat, std::string text, send_options options = {}) const {
            return wait<message>("api::send_message",
                [this, chat, text = std::move(text), options = std::move(options)](auto callback) mutable {
                    auto finish = [callback = std::move(callback)](const error& err, const message& value) mutable {
                        callback(err, value);
                    };
                    if (std::holds_alternative<std::int64_t>(chat))
                        return runtime_->client->send_message(std::get<std::int64_t>(chat), std::move(text),
                            std::move(options), std::move(finish));
                    else
                        return runtime_->client->send_message(std::string_view(std::get<std::string>(chat)),
                            std::move(text), std::move(options), std::move(finish));
                });
        }

        [[nodiscard]] message send_message(const send_message_args& args) const {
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
            return send_message(args.chat_id, args.text, std::move(options));
        }

        [[nodiscard]] json::value edit_message_text(const chat_ref& chat, const std::int64_t message_id,
            std::string text, send_options options = {}) const {
            return wait<json::value>("api::edit_message_text",
                [this, chat, message_id, text = std::move(text), options = std::move(options)](
                    auto callback) mutable {
                    auto finish = [callback = std::move(callback)](const error& err, const json::value& value) mutable {
                        callback(err, value);
                    };
                    if (std::holds_alternative<std::int64_t>(chat))
                        return runtime_->client->edit_message_text(std::get<std::int64_t>(chat), message_id,
                            std::move(text), std::move(options), std::move(finish));
                    else
                        return runtime_->client->edit_message_text(std::string_view(std::get<std::string>(chat)),
                            message_id, std::move(text), std::move(options), std::move(finish));
                });
        }

        [[nodiscard]] bool delete_message(const chat_ref& chat, const std::int64_t message_id) const {
            return wait<bool>("api::delete_message", [this, chat, message_id](auto callback) mutable {
                auto finish = [callback = std::move(callback)](const error& err, bool value) mutable {
                    callback(err, value);
                };
                if (std::holds_alternative<std::int64_t>(chat))
                    return runtime_->client->delete_message(std::get<std::int64_t>(chat), message_id, std::move(finish));
                else
                    return runtime_->client->delete_message(std::string_view(std::get<std::string>(chat)), message_id,
                        std::move(finish));
            });
        }

        [[nodiscard]] bool send_chat_action(const chat_ref& chat, const std::string_view action = "typing") const {
            return wait<bool>("api::send_chat_action",
                [this, chat, action = std::string(action)](auto callback) mutable {
                    auto finish = [callback = std::move(callback)](const error& err, bool value) mutable {
                        callback(err, value);
                    };
                    if (std::holds_alternative<std::int64_t>(chat))
                        return runtime_->client->send_chat_action(std::get<std::int64_t>(chat), action, std::move(finish));
                    else
                        return runtime_->client->send_chat_action(std::string_view(std::get<std::string>(chat)), action,
                            std::move(finish));
                });
        }

        [[nodiscard]] bool answer_callback_query(const std::string_view id, std::string text = {},
            const bool show_alert = false) const {
            return wait<bool>("api::answer_callback_query",
                [this, id = std::string(id), text = std::move(text), show_alert](auto callback) mutable {
                    return runtime_->client->answer_callback_query(id, std::move(text), show_alert, {}, 0,
                        [callback = std::move(callback)](const error& err, bool value) mutable {
                            callback(err, value);
                        });
                });
        }

        [[nodiscard]] json::value answer_inline_query(const std::string_view id, json::array results,
            const int cache_time = 0, const bool is_personal = false, std::string next_offset = {}) const {
            return wait<json::value>("api::answer_inline_query",
                [this, id = std::string(id), results = std::move(results), cache_time, is_personal,
                    next_offset = std::move(next_offset)](auto callback) mutable {
                    return runtime_->client->answer_inline_query(id, std::move(results), cache_time, is_personal,
                        std::move(next_offset), std::move(callback));
                });
        }

        [[nodiscard]] std::string answer_web_app_query(const std::string_view id, json::value result) const {
            return wait<std::string>("api::answer_web_app_query",
                [this, id = std::string(id), result = std::move(result)](auto callback) mutable {
                    return runtime_->client->answer_web_app_query(id, std::move(result),
                        [callback = std::move(callback)](const error& err, const std::string& value) mutable {
                            callback(err, value);
                        });
                });
        }

        [[nodiscard]] message send_photo(const chat_ref& chat, std::variant<std::string, file_source> media,
            std::string caption = {}, send_options options = {}) const {
            return wait<message>("api::send_photo",
                [this, chat, media = std::move(media), caption = std::move(caption),
                    options = std::move(options)](auto callback) mutable {
                    auto finish = [callback = std::move(callback)](const error& err, const message& value) mutable {
                        callback(err, value);
                    };
                    if (std::holds_alternative<std::string>(media)) {
                        const auto& id = std::get<std::string>(media);
                        if (std::holds_alternative<std::int64_t>(chat))
                            return runtime_->client->send_photo(std::get<std::int64_t>(chat), id, caption, options,
                                std::move(finish));
                        else
                            return runtime_->client->send_photo(std::string_view(std::get<std::string>(chat)), id, caption,
                                options, std::move(finish));
                    } else {
                        auto source = std::get<file_source>(media);
                        if (std::holds_alternative<std::int64_t>(chat))
                            return runtime_->client->send_photo(std::get<std::int64_t>(chat), std::move(source), caption,
                                options, std::move(finish));
                        else
                            return runtime_->client->send_photo(std::string_view(std::get<std::string>(chat)),
                                std::move(source), caption, options, std::move(finish));
                    }
                });
        }

        [[nodiscard]] message send_document(const chat_ref& chat, std::variant<std::string, file_source> media,
            std::string caption = {}, send_options options = {}) const {
            return wait<message>("api::send_document",
                [this, chat, media = std::move(media), caption = std::move(caption),
                    options = std::move(options)](auto callback) mutable {
                    auto finish = [callback = std::move(callback)](const error& err, const message& value) mutable {
                        callback(err, value);
                    };
                    if (std::holds_alternative<std::string>(media)) {
                        const auto& id = std::get<std::string>(media);
                        if (std::holds_alternative<std::int64_t>(chat))
                            return runtime_->client->send_document(std::get<std::int64_t>(chat), id, caption, options,
                                std::move(finish));
                        else
                            return runtime_->client->send_document(std::string_view(std::get<std::string>(chat)), id,
                                caption, options, std::move(finish));
                    } else {
                        auto source = std::get<file_source>(media);
                        if (std::holds_alternative<std::int64_t>(chat))
                            return runtime_->client->send_document(std::get<std::int64_t>(chat), std::move(source), caption,
                                options, std::move(finish));
                        else
                            return runtime_->client->send_document(std::string_view(std::get<std::string>(chat)),
                                std::move(source), caption, options, std::move(finish));
                    }
                });
        }

        [[nodiscard]] file get_file(const std::string_view file_id) const {
            return wait<file>("api::get_file", [this, id = std::string(file_id)](auto callback) mutable {
                return runtime_->client->get_file(id,
                    [callback = std::move(callback)](const error& err, const file& value) mutable {
                        callback(err, value);
                    });
            });
        }

        [[nodiscard]] chat get_chat(const chat_ref& target) const {
            return wait<chat>("api::get_chat", [this, target](auto callback) mutable {
                return runtime_->client->get_chat(target,
                    [callback = std::move(callback)](const error& err, const chat& value) mutable {
                        callback(err, value);
                    });
            });
        }

        [[nodiscard]] std::vector<bot_command> get_my_commands(std::string language_code = {}) const {
            return wait<std::vector<bot_command>>("api::get_my_commands",
                [this, language_code = std::move(language_code)](auto callback) mutable {
                    return runtime_->client->get_my_commands(
                        [callback = std::move(callback)](const error& err, const std::vector<bot_command>& value) mutable {
                            callback(err, value);
                        },
                        std::move(language_code));
                });
        }

        [[nodiscard]] bool set_my_commands(const std::vector<bot_command>& commands,
            std::string language_code = {}) const {
            return wait<bool>("api::set_my_commands",
                [this, commands, language_code = std::move(language_code)](auto callback) mutable {
                    return runtime_->client->set_my_commands(commands, std::move(language_code), std::nullopt,
                        [callback = std::move(callback)](const error& err, bool value) mutable {
                            callback(err, value);
                        });
                });
        }

        [[nodiscard]] std::string download_file(const std::string_view file_path) const {
            return wait<std::string>("api::download_file",
                [this, path = std::string(file_path)](auto callback) mutable {
                    return runtime_->client->download_file(path,
                        [callback = std::move(callback)](const error& err, const std::string& value) mutable {
                            callback(err, value);
                        });
                });
        }

        [[nodiscard]] bool download_file_to_path(const std::string_view file_path,
            std::filesystem::path destination) const {
            return wait<bool>("api::download_file_to_path",
                [this, path = std::string(file_path), destination = std::move(destination)](auto callback) mutable {
                    return runtime_->client->download_file_to_path(path, destination,
                        [callback = std::move(callback)](const error& err, bool value) mutable {
                            callback(err, value);
                        });
                });
        }

        [[nodiscard]] bool set_webhook(const set_webhook_args& args) const {
            return wait<bool>("api::set_webhook", [this, args](auto callback) mutable {
                return runtime_->client->set_webhook(args,
                    [callback = std::move(callback)](const error& err, bool value) mutable {
                        callback(err, value);
                    });
            });
        }

        [[nodiscard]] bool delete_webhook(const bool drop_pending_updates = false) const {
            return wait<bool>("api::delete_webhook", [this, drop_pending_updates](auto callback) mutable {
                return runtime_->client->delete_webhook(drop_pending_updates,
                    [callback = std::move(callback)](const error& err, bool value) mutable {
                        callback(err, value);
                    });
            });
        }

        [[nodiscard]] bool set_chat_menu_button(const std::optional<std::int64_t> chat_id,
            const json::object& menu_button) const {
            return wait<bool>("api::set_chat_menu_button",
                [this, chat_id, menu_button](auto callback) mutable {
                    return runtime_->client->set_chat_menu_button(chat_id, menu_button,
                        [callback = std::move(callback)](const error& err, bool value) mutable {
                            callback(err, value);
                        });
                });
        }

        [[nodiscard]] bool set_mini_app_menu(const std::string& text, const std::string& url) const {
            menu_button_web_app menu {text, {url}};
            return set_chat_menu_button(std::nullopt, menu.to_json());
        }

    private:
        // Starts an async operation and waits for its (error, value) pair; enforces timeout_ if it is set
        template <typename T, typename Starter>
        [[nodiscard]] T wait(const char* what, Starter&& starter) const {
            runtime_->ensure_not_io_thread(what);
            auto promise = std::make_shared<std::promise<std::pair<error, T>>>();
            auto future = promise->get_future();
            const http_client::request_id request_id = starter([promise](const error& err, const T& value) mutable {
                try {
                    promise->set_value({err, value});
                } catch (...) {
                }
            });
            if (timeout_.count() > 0) {
                if (future.wait_for(timeout_) != std::future_status::ready &&
                    future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
                    if (request_id != 0) runtime_->client->cancel_request(request_id);
                    error err;
                    err.code = make_error_code(errc::request_timeout);
                    err.description = std::string(what) + " timed out";
                    throw error_exception(err);
                }
            }
            auto result = future.get();
            if (result.first) throw error_exception(result.first);
            return std::move(result.second);
        }

        std::shared_ptr<detail::runtime> runtime_;
        std::chrono::milliseconds timeout_ {0};
    };

    // A blocking bot facade: handlers are registered through the adapter, polling runs on the adapter's io thread.
    // Handlers use async context helpers (ctx.reply, ...); blocking calls from the main thread may be used between them.
    // Blocking bot facade: handler registration and polling control are forwarded to the io thread of the adapter,
    // so the main thread can use ordinary blocking code between run() calls
    class bot {
    public:
        // Creates the adapter runtime with a bot router; token and options are passed to the API client
        explicit bot(std::string token, api_options options = {})
            : runtime_(std::make_shared<detail::runtime>(std::move(token), std::move(options), true)) {}

        explicit bot(std::shared_ptr<detail::runtime> runtime) : runtime_(std::move(runtime)) {}

        // Blocking Bot API client bound to the same io thread
        [[nodiscard]] sync::api api() const { return sync::api(runtime_); }
        [[nodiscard]] const std::shared_ptr<telegram::api>& native_api() const noexcept { return runtime_->client; }
        [[nodiscard]] const std::shared_ptr<telegram::bot>& native_bot() const noexcept { return runtime_->router; }
        [[nodiscard]] asio::io_context& io_context() const noexcept { return runtime_->state_->io; }

        // Handler registration mirrors telegram::bot; the same contexts and middlewares are used
        using subscription_id = telegram::bot::subscription_id;
        using command_handler = telegram::bot::command_handler;
        using message_handler = telegram::bot::message_handler;
        using callback_query_handler = telegram::bot::callback_query_handler;
        using inline_query_handler = telegram::bot::inline_query_handler;
        using web_app_data_handler = telegram::bot::web_app_data_handler;
        using update_handler = telegram::bot::update_handler;
        using error_handler = telegram::bot::error_handler;
        using exception_handler = telegram::bot::exception_handler;
        using middleware = telegram::middleware;

        subscription_id on_command(std::string_view command, command_handler handler) {
            return on_io("bot::on_command", [this, command = std::string(command), handler = std::move(handler)]() mutable {
                return runtime_->router->on_command(command, std::move(handler));
            });
        }
        subscription_id on_command(std::string_view command, std::string description, command_handler handler) {
            return on_io("bot::on_command", [this, command = std::string(command),
                                                description = std::move(description), handler = std::move(handler)]() mutable {
                return runtime_->router->on_command(command, std::move(description), std::move(handler));
            });
        }
        subscription_id add_command(std::string_view command, command_handler handler, std::string description = {}) {
            return on_io("bot::add_command", [this, command = std::string(command), handler = std::move(handler),
                                                 description = std::move(description)]() mutable {
                return runtime_->router->add_command(command, std::move(handler), std::move(description));
            });
        }
        subscription_id on_text(message_handler handler) {
            return on_io("bot::on_text", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_text(std::move(handler));
            });
        }
        subscription_id on_message(message_handler handler) {
            return on_io("bot::on_message", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_message(std::move(handler));
            });
        }
        subscription_id on_web_app_data(web_app_data_handler handler) {
            return on_io("bot::on_web_app_data", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_web_app_data(std::move(handler));
            });
        }
        subscription_id on_callback_query(callback_query_handler handler) {
            return on_io("bot::on_callback_query", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_callback_query(std::move(handler));
            });
        }
        subscription_id on_callback(const std::string_view data, callback_query_handler handler) {
            return on_io("bot::on_callback", [this, data = std::string(data), handler = std::move(handler)]() mutable {
                return runtime_->router->on_callback(data, std::move(handler));
            });
        }
        subscription_id on_callback_prefix(const std::string_view prefix, callback_query_handler handler) {
            return on_io("bot::on_callback_prefix", [this, prefix = std::string(prefix),
                                                        handler = std::move(handler)]() mutable {
                return runtime_->router->on_callback_prefix(prefix, std::move(handler));
            });
        }
        subscription_id on_callback_regex(const std::string& pattern, callback_query_handler handler) {
            return on_io("bot::on_callback_regex", [this, pattern, handler = std::move(handler)]() mutable {
                return runtime_->router->on_callback_regex(pattern, std::move(handler));
            });
        }
        subscription_id on_inline_query(inline_query_handler handler) {
            return on_io("bot::on_inline_query", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_inline_query(std::move(handler));
            });
        }
        subscription_id on_chosen_inline_result(
            std::function<void(const chosen_inline_result&, telegram::api&)> handler) {
            return on_io("bot::on_chosen_inline_result", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_chosen_inline_result(std::move(handler));
            });
        }
        subscription_id on_pre_checkout_query(
            std::function<void(const pre_checkout_query&, telegram::api&)> handler) {
            return on_io("bot::on_pre_checkout_query", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_pre_checkout_query(std::move(handler));
            });
        }
        subscription_id on_update(update_handler handler) {
            return on_io("bot::on_update", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_update(std::move(handler));
            });
        }
        subscription_id on_polling_error(error_handler handler) {
            return on_io("bot::on_polling_error", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_polling_error(std::move(handler));
            });
        }
        subscription_id on_handler_error(exception_handler handler) {
            return on_io("bot::on_handler_error", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->on_handler_error(std::move(handler));
            });
        }
        subscription_id use(middleware handler) {
            return on_io("bot::use", [this, handler = std::move(handler)]() mutable {
                return runtime_->router->use(std::move(handler));
            });
        }
        bool off(const subscription_id id) {
            return on_io("bot::off", [this, id] { return runtime_->router->off(id); });
        }
        void set_username(std::string username) {
            on_io("bot::set_username", [this, username = std::move(username)]() mutable {
                runtime_->router->set_username(std::move(username));
            });
        }
        void set_commands(std::initializer_list<std::pair<std::string_view, std::string_view>> commands,
            const std::string& language_code = {}, telegram::api::bool_cb callback = {}) {
            std::vector<bot_command> list;
            for (const auto& [command, description] : commands)
                list.push_back(bot_command {std::string(command), std::string(description)});
            on_io("bot::set_commands", [this, list = std::move(list), language_code, callback = std::move(callback)]() mutable {
                runtime_->router->set_commands(list, language_code, std::move(callback));
            });
        }
        void set_commands_from_handlers(std::string language_code = {}, telegram::api::bool_cb callback = {}) {
            on_io("bot::set_commands_from_handlers", [this, language_code = std::move(language_code),
                                                         callback = std::move(callback)]() mutable {
                runtime_->router->set_commands_from_handlers(language_code, std::move(callback));
            });
        }
        void set_mini_app_menu(std::string text, std::string url, telegram::api::bool_cb callback = {}) {
            on_io("bot::set_mini_app_menu", [this, text = std::move(text), url = std::move(url),
                                                callback = std::move(callback)]() mutable {
                runtime_->router->set_mini_app_menu(std::move(text), std::move(url), std::move(callback));
            });
        }
        void start_polling(polling_options options = {}) {
            on_io("bot::start_polling", [this, options = std::move(options)]() mutable {
                runtime_->router->start_polling(std::move(options));
            });
        }
        void start_polling_clean(polling_options options = {}, std::function<void(const error&)> callback = {}) {
            on_io("bot::start_polling_clean", [this, options = std::move(options), callback = std::move(callback)]() mutable {
                runtime_->router->start_polling_clean(std::move(options), std::move(callback));
            });
        }
        void stop_polling() {
            on_io("bot::stop_polling", [this] { runtime_->router->stop_polling(); });
        }
        [[nodiscard]] bool polling() const { return runtime_->router->polling(); }
        [[nodiscard]] std::int64_t offset() const { return runtime_->router->offset(); }

        // Blocks until stop() or one of the signals; polling should already be started
        void run(const std::initializer_list<int> signals = {SIGINT, SIGTERM}) {
            runtime_->ensure_not_io_thread("bot::run");
            {
                std::lock_guard lock(runtime_->stop_mutex);
                runtime_->stop_requested = false;
            }
            auto signal_set = std::make_shared<asio::signal_set>(runtime_->state_->io);
            if (signals.size() != 0) {
                for (const int signal : signals) signal_set->add(signal);
                signal_set->async_wait([this, signal_set](const error_code& ec, int) {
                    if (!ec) runtime_->request_stop();
                });
            }
            std::unique_lock lock(runtime_->stop_mutex);
            runtime_->stop_cv.wait(lock, [this] { return runtime_->stop_requested; });
            lock.unlock();
            if (signals.size() != 0) {
                asio::post(runtime_->state_->io, [signal_set] { signal_set->cancel(); });
            }
        }

        // Requests stop of run() from any thread
        void stop() {
            runtime_->ensure_not_io_thread("bot::stop");
            runtime_->request_stop();
        }

    private:
        // Runs a registration call on the io thread and waits for its result
        template <typename Function>
        auto on_io(const char* what, Function&& function) -> std::invoke_result_t<Function> {
            return runtime_->on_io(what, std::forward<Function>(function));
        }

        std::shared_ptr<detail::runtime> runtime_;
    };

} // namespace ashprenger::telegram::sync

#endif //ASHPRENGER_TELEGRAM_SYNC_HPP
