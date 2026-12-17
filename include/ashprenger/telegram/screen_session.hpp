// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Ephemeral screen sessions: one live inline-keyboard message per chat, a serialized actor per chat and
// "disappearing buttons" behaviour (the previous screen is deleted before the next one is sent).
//
// Typical usage: a bot handler builds a screen (title + rows of buttons with stable callback keys) and calls
// show_menu(). The manager owns a per-chat strand and a FIFO queue of UI operations, so deleting the old menu,
// sending text messages and showing the next menu keep the order in which they were requested. Operations of one
// chat never interleave; different chats are independent and run concurrently.
//
// The manager is transport-only: navigation stacks, roles/rights, input prompts and action handling belong to the
// application (the screens it builds). This keeps the component small and usable by any bot built on telegram::api.

#ifndef ASHPRENGER_TELEGRAM_SCREEN_SESSION_HPP
#define ASHPRENGER_TELEGRAM_SCREEN_SESSION_HPP

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <ashprenger/json.hpp>

#include "api.hpp"
#include "args.hpp"
#include "awaitable.hpp"
#include "error.hpp"
#include "keyboard.hpp"
#include "types.hpp"

namespace ashprenger::telegram {

    namespace screen_detail {
        namespace asio = boost::asio;

        inline bool valid_callback_key(const std::string_view key) {
            return !key.empty() && key.size() <= 64;
        }
    } // namespace screen_detail

    // One inline button of a screen. key is the stable callback_data (1..64 bytes, never a localised label); text is
    // what the user sees.
    struct screen_button {
        std::string key;
        std::string text;

        static screen_button callback(std::string key, std::string text) {
            return screen_button {std::move(key), std::move(text)};
        }
    };

    // What is shown in the live menu message: the title and rows of callback buttons. An empty rows list produces a
    // message without a keyboard (an input prompt screen).
    struct screen {
        std::string title;
        std::vector<std::vector<screen_button>> rows;

        screen& add_row(std::vector<screen_button> row) {
            rows.push_back(std::move(row));
            return *this;
        }

        screen& add_button(screen_button button) {
            if (rows.empty()) rows.emplace_back();
            rows.back().push_back(std::move(button));
            return *this;
        }

        [[nodiscard]] bool has_buttons() const {
            for (const auto& row : rows)
                if (!row.empty()) return true;
            return false;
        }
    };

    // Per-show options: extra send options (parse mode, disable notification, ...) and an override of the delay
    // between deleting the previous screen and sending the new one.
    struct screen_show_options {
        send_options message;
        std::optional<std::chrono::milliseconds> replace_delay;
    };

    // Options of the manager. on_error is called on the chat strand for API errors of send/render operations.
    struct screen_session_options {
        std::chrono::milliseconds replace_delay {500};
        std::function<void(const error&)> on_error;
    };

    class screen_session_manager : public std::enable_shared_from_this<screen_session_manager> {
    public:
        static std::shared_ptr<screen_session_manager> create(asio::any_io_executor executor, std::shared_ptr<api> tg,
            screen_session_options options = {}) {
            if (!tg) throw std::invalid_argument("screen_session_manager::create: api is null");
            return std::shared_ptr<screen_session_manager>(
                new screen_session_manager(std::move(executor), std::move(tg), std::move(options)));
        }

        virtual ~screen_session_manager() = default;

        // Shows a new screen in the chat: deletes the current live menu (if any), waits the replace delay and sends
        // the screen. Consecutive show_menu calls without other operations between them are coalesced, and a show
        // that becomes stale while waiting is not sent (the next queued render sends the latest screen).
        // Throws std::invalid_argument when a button has an empty or too long callback key.
        void show_menu(const std::int64_t chat_id, screen view, screen_show_options options = {}) {
            for (const auto& row : view.rows)
                for (const auto& button : row)
                    if (!screen_detail::valid_callback_key(button.key))
                        throw std::invalid_argument(
                            "screen_session_manager::show_menu: callback data must be 1..64 bytes");
            if (stopped_.load(std::memory_order_relaxed)) return;

            const auto state = state_for(chat_id);
            auto self = shared_from_this();
            screen_detail::asio::post(state->strand,
                [this, self, state, chat_id, view = std::move(view), options = std::move(options)]() mutable {
                    if (state->stopping) return;
                    const auto generation = ++state->next_generation;
                    state->latest_show_generation = generation;

                    if (!state->queue.empty() && state->queue.back().kind == task_kind::render &&
                        state->queue.back().epoch == state->epoch) {
                        // The previous render has not started yet: show the latest screen instead of two screens
                        auto& pending = state->queue.back();
                        pending.view = std::move(view);
                        pending.options = std::move(options);
                        pending.generation = generation;
                    } else {
                        task entry;
                        entry.kind = task_kind::render;
                        entry.epoch = state->epoch;
                        entry.generation = generation;
                        entry.view = std::move(view);
                        entry.options = std::move(options);
                        state->queue.push_back(std::move(entry));
                    }
                    start_worker(self, state, chat_id);
                });
        }

        // Deletes the live menu message of the chat (if one is shown). Safe to call repeatedly.
        void delete_menu(const std::int64_t chat_id) {
            if (stopped_.load(std::memory_order_relaxed)) return;
            const auto state = state_for(chat_id);
            auto self = shared_from_this();
            screen_detail::asio::post(state->strand, [this, self, state, chat_id] {
                if (state->stopping) return;
                enqueue(state, task_kind::delete_menu);
                start_worker(self, state, chat_id);
            });
        }

        // Sends a text message serialized with the menu operations of the chat (so it keeps its order relative to
        // delete_menu/show_menu). The callback (if any) runs on the chat strand.
        void send_message(const std::int64_t chat_id, std::string text, send_options options = {},
            api::message_cb callback = {}) {
            if (stopped_.load(std::memory_order_relaxed)) return;
            const auto state = state_for(chat_id);
            auto self = shared_from_this();
            screen_detail::asio::post(state->strand,
                [this, self, state, chat_id, text = std::move(text), options = std::move(options),
                    callback = std::move(callback)]() mutable {
                    if (state->stopping) return;
                    task entry;
                    entry.kind = task_kind::send_message;
                    entry.epoch = state->epoch;
                    entry.text = std::move(text);
                    entry.send = std::move(options);
                    entry.message_callback = std::move(callback);
                    state->queue.push_back(std::move(entry));
                    start_worker(self, state, chat_id);
                });
        }

        // Deletes an arbitrary message of the chat (e.g. a stray user message) serialized with the UI operations.
        // Errors are ignored: the message may already be deleted or too old
        void delete_message(const std::int64_t chat_id, const std::int64_t message_id) {
            if (stopped_.load(std::memory_order_relaxed)) return;
            const auto state = state_for(chat_id);
            auto self = shared_from_this();
            screen_detail::asio::post(state->strand,
                [this, self, state, chat_id, message_id] {
                    if (state->stopping) return;
                    task entry;
                    entry.kind = task_kind::delete_message;
                    entry.epoch = state->epoch;
                    entry.message_id = message_id;
                    state->queue.push_back(std::move(entry));
                    start_worker(self, state, chat_id);
                });
        }

        // Restarts the screen state of the chat (for example on /start): cancels queued operations and an in-flight
        // render, deletes the live menu and starts a new epoch. Operations requested after reset belong to the new
        // epoch and keep their order.
        void reset(const std::int64_t chat_id) {
            if (stopped_.load(std::memory_order_relaxed)) return;
            const auto state = state_for(chat_id);
            auto self = shared_from_this();
            screen_detail::asio::post(state->strand, [this, self, state, chat_id] {
                ++state->epoch;
                state->queue.clear();
                if (state->delay_timer) state->delay_timer->cancel();
                if (state->stopping) return;
                enqueue(state, task_kind::delete_menu);
                start_worker(self, state, chat_id);
            });
        }

        // Stops all workers: pending operations are dropped, pending delays are cancelled and in-flight operations
        // finish without delivering results. The transports (api/http_client) stay owned by the caller.
        void stop() {
            std::vector<std::shared_ptr<chat_state>> states;
            {
                std::lock_guard lock(states_mutex_);
                if (stopped_.exchange(true)) return;
                states.reserve(states_.size());
                for (const auto& [id, state] : states_) states.push_back(state);
            }
            for (const auto& state : states) {
                screen_detail::asio::post(state->strand, [state] {
                    state->stopping = true;
                    ++state->epoch;
                    state->queue.clear();
                    if (state->delay_timer) state->delay_timer->cancel();
                });
            }
        }

        // The id of the live menu message of the chat, if one is shown (thread-safe snapshot for tests/monitoring)
        [[nodiscard]] std::optional<std::int64_t> live_message_id(const std::int64_t chat_id) const {
            const auto state = find_state(chat_id);
            if (!state) return std::nullopt;
            const auto id = state->live_id.load(std::memory_order_relaxed);
            if (id == 0) return std::nullopt;
            return id;
        }

        // Forgets the state of the chat (after reset the worker finishes and the state is removed on the next
        // operation/forget). Use after the session/chat is closed
        void forget(const std::int64_t chat_id) {
            reset(chat_id);
            std::lock_guard lock(states_mutex_);
            states_.erase(chat_id);
        }

        [[nodiscard]] const std::shared_ptr<api>& api_client() const noexcept { return client_.native(); }

    private:
        enum class task_kind { render, delete_menu, send_message, delete_message };

        struct task {
            task_kind kind {task_kind::render};
            std::uint64_t epoch {0};
            std::uint64_t generation {0};
            screen view;
            screen_show_options options;
            std::string text;
            send_options send;
            api::message_cb message_callback;
            std::int64_t message_id {0};
        };

        struct chat_state {
            explicit chat_state(const asio::any_io_executor& base)
                : strand(screen_detail::asio::make_strand(base)) {}

            screen_detail::asio::strand<screen_detail::asio::any_io_executor> strand;
            std::deque<task> queue;
            bool worker_running {false};
            bool stopping {false};
            std::uint64_t epoch {0};
            std::uint64_t next_generation {0};
            std::uint64_t latest_show_generation {0};
            std::optional<std::int64_t> menu_id;
            std::atomic<std::int64_t> live_id {0};
            std::shared_ptr<screen_detail::asio::steady_timer> delay_timer;
        };

        screen_session_manager(asio::any_io_executor executor, std::shared_ptr<api> tg,
            screen_session_options options)
            : executor_(std::move(executor)),
              client_(std::move(tg)),
              options_(std::move(options)) {}

        [[nodiscard]] std::shared_ptr<chat_state> find_state(const std::int64_t chat_id) const {
            std::lock_guard lock(states_mutex_);
            const auto it = states_.find(chat_id);
            return it == states_.end() ? nullptr : it->second;
        }

        [[nodiscard]] std::shared_ptr<chat_state> state_for(const std::int64_t chat_id) {
            std::lock_guard lock(states_mutex_);
            const auto it = states_.find(chat_id);
            if (it != states_.end()) return it->second;
            auto state = std::make_shared<chat_state>(executor_);
            states_.emplace(chat_id, state);
            return state;
        }

        void enqueue(const std::shared_ptr<chat_state>& state, const task_kind kind) {
            task entry;
            entry.kind = kind;
            entry.epoch = state->epoch;
            state->queue.push_back(std::move(entry));
        }

        void start_worker(const std::shared_ptr<screen_session_manager>& self,
            const std::shared_ptr<chat_state>& state, const std::int64_t chat_id) {
            if (state->worker_running || state->stopping || state->queue.empty()) return;
            state->worker_running = true;
            screen_detail::asio::co_spawn(state->strand, worker(self, state, chat_id),
                screen_detail::asio::detached);
        }

        static screen_detail::asio::awaitable<void> worker(std::shared_ptr<screen_session_manager> self,
            std::shared_ptr<chat_state> state, const std::int64_t chat_id) {
            while (!state->stopping && !state->queue.empty()) {
                task current = std::move(state->queue.front());
                state->queue.pop_front();
                if (current.epoch != state->epoch) continue;
                try {
                    co_await execute(self, state, chat_id, std::move(current));
                } catch (...) {
                    // Every expected API failure is handled inside execute(); keep the worker alive on anything else
                }
            }
            state->worker_running = false;
        }

        static screen_detail::asio::awaitable<void> execute(const std::shared_ptr<screen_session_manager>& self,
            const std::shared_ptr<chat_state>& state, const std::int64_t chat_id, task current) {
            switch (current.kind) {
                case task_kind::render:
                    co_await render(self, state, chat_id, std::move(current));
                    break;
                case task_kind::delete_menu:
                    co_await delete_live_menu(self, state, chat_id);
                    break;
                case task_kind::send_message: {
                    error result;
                    message sent;
                    try {
                        sent = co_await self->client_.send_message(chat_id, std::move(current.text),
                            std::move(current.send));
                    } catch (const error_exception& exception) {
                        result = exception.details();
                    }
                    if (state->stopping) co_return;
                    if (current.message_callback) {
                        try {
                            current.message_callback(result, sent);
                        } catch (...) {
                        }
                    } else if (result) {
                        self->report_error(result);
                    }
                    break;
                }
                case task_kind::delete_message:
                    try {
                        co_await self->client_.delete_message(chat_id, current.message_id);
                    } catch (const error_exception&) {
                        // The message may be already deleted or too old: ignored on purpose
                    }
                    break;
            }
        }

        static screen_detail::asio::awaitable<void> delete_live_menu(
            const std::shared_ptr<screen_session_manager>& self, const std::shared_ptr<chat_state>& state,
            const std::int64_t chat_id) {
            if (!state->menu_id) co_return;
            const std::int64_t id = *state->menu_id;
            state->menu_id.reset();
            state->live_id.store(0, std::memory_order_relaxed);
            try {
                co_await self->client_.delete_message(chat_id, id);
            } catch (const error_exception&) {
                // The previous menu can be already deleted or too old; a new screen replaces it anyway
            }
        }

        static screen_detail::asio::awaitable<void> render(const std::shared_ptr<screen_session_manager>& self,
            const std::shared_ptr<chat_state>& state, const std::int64_t chat_id, task current) {
            co_await delete_live_menu(self, state, chat_id);
            if (state->stopping || current.epoch != state->epoch) co_return;

            const auto delay = current.options.replace_delay.value_or(self->options_.replace_delay);
            if (delay.count() > 0) {
                if (!state->delay_timer)
                    state->delay_timer = std::make_shared<screen_detail::asio::steady_timer>(state->strand);
                state->delay_timer->expires_after(delay);
                boost::system::error_code ec;
                co_await state->delay_timer->async_wait(
                    screen_detail::asio::redirect_error(screen_detail::asio::use_awaitable, ec));
                if (state->stopping || current.epoch != state->epoch) co_return;
            }

            // A newer show_menu arrived while waiting: do not send the stale screen. The newer render task (or the
            // coalesced one) will send the latest screen in its turn
            if (state->latest_show_generation != current.generation) co_return;

            send_options options = current.options.message;
            if (current.view.has_buttons()) {
                inline_keyboard_markup keyboard;
                for (const auto& row : current.view.rows) {
                    if (row.empty()) continue;
                    std::vector<inline_keyboard_button> buttons;
                    buttons.reserve(row.size());
                    for (const auto& button : row)
                        buttons.push_back(inline_keyboard_button::callback(button.text, button.key));
                    keyboard.add_row(std::move(buttons));
                }
                options.reply_markup = markup_json(keyboard);
            } else {
                options.reply_markup.reset();
            }

            try {
                const message sent = co_await self->client_.send_message(chat_id, current.view.title,
                    std::move(options));
                if (state->stopping || current.epoch != state->epoch) {
                    // reset() happened while the send was in flight: remove the orphan menu message
                    try {
                        co_await self->client_.delete_message(chat_id, sent.message_id);
                    } catch (const error_exception&) {
                    }
                    co_return;
                }
                state->menu_id = sent.message_id;
                state->live_id.store(sent.message_id, std::memory_order_relaxed);
            } catch (const error_exception& exception) {
                if (!state->stopping && current.epoch == state->epoch) self->report_error(exception.details());
            }
        }

        void report_error(const error& err) const {
            if (!options_.on_error) return;
            try {
                options_.on_error(err);
            } catch (...) {
            }
        }

        asio::any_io_executor executor_;
        awaitable::api client_;
        screen_session_options options_;
        mutable std::mutex states_mutex_;
        std::unordered_map<std::int64_t, std::shared_ptr<chat_state>> states_;
        std::atomic<bool> stopped_ {false};
    };

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_SCREEN_SESSION_HPP
