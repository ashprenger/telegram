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
//
// Threading and lifetime: public methods may be called from any thread; they only post work to the per-chat strand.
// Tasks and workers hold shared_ptr to the manager, so pending work keeps it alive until it runs or the executor is
// stopped. All callbacks (on_error and send_message callbacks) run on the chat strand, never inline in the caller.
// The per-chat state is kept in states_ until stop() or forget(chat_id); long-running bots with many ephemeral chats
// should call forget() when a conversation ends so the map does not grow without bound.
//
// Not represented here (and intentionally left to the application): callback_data routing, navigation history,
// permission checks, message text localisation and "text input prompt" state machines.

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
#include <boost/asio/error.hpp>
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

        // Error delivered to send_message callbacks whose queued or in-flight operation was dropped by reset(),
        // stop() or forget(). The code is the standard Asio "operation aborted" code, so callers can distinguish
        // cancellation from transport/API failures without parsing description strings.
        inline error cancelled_error(const std::string_view reason) {
            error result;
            result.code = boost::asio::error::operation_aborted;
            result.description = std::string(reason);
            return result;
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

        // Appends a complete row of buttons (an empty row is allowed and is skipped when the keyboard is built).
        screen& add_row(std::vector<screen_button> row) {
            rows.push_back(std::move(row));
            return *this;
        }

        // Appends one button to the last row, creating a row when there is none yet (fluent style).
        screen& add_button(screen_button button) {
            if (rows.empty()) rows.emplace_back();
            rows.back().push_back(std::move(button));
            return *this;
        }

        // True when at least one non-empty row exists. Empty screens are sent as plain text prompts (no reply_markup).
        [[nodiscard]] bool has_buttons() const {
            for (const auto& row : rows)
                if (!row.empty()) return true;
            return false;
        }
    };

    // Per-show options: extra send options (parse mode, disable notification, ...) and an override of the delay
    // between deleting the previous screen and sending the new one. Note that message.reply_markup is replaced by the
    // keyboard generated from the screen (or cleared for an empty screen), so menus cannot accidentally keep an old
    // inline keyboard from copied send_options.
    struct screen_show_options {
        send_options message;
        std::optional<std::chrono::milliseconds> replace_delay;
    };

    // Options of the manager. replace_delay is the default pause between deleting the live menu and sending its
    // replacement (keeps Telegram clients from flashing a deleted message before the next one arrives). on_error is
    // called on the chat strand for API errors of render and of send_message() calls without a callback; exceptions
    // thrown by it are swallowed so they never break the worker loop. API failures and cancellations of
    // send_message(text, ..., cb) go to cb instead (when cb is provided), not to on_error.
    struct screen_session_options {
        std::chrono::milliseconds replace_delay {500};
        std::function<void(const error&)> on_error;
    };

    // Per-chat UI actor. All public methods are thread-safe (mutex-protected state lookup + strand posts); all
    // per-chat state (queue, menu id, epoch) is touched only on that chat's strand by task handlers and the worker.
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
        // Every call advances a per-chat generation; the generation is what tells a delayed render whether a newer
        // show_menu has arrived while it was sleeping in the replace delay. A render still waiting in the queue is
        // replaced in place; a render already sleeping in its delay is woken immediately (the delay timer is
        // cancelled), notices it is stale and exits, so the newest render runs its delay only once instead of both
        // delays back to back.
        // Throws std::invalid_argument when a button has an empty or too long callback key (validated synchronously
        // before anything is posted, even if the manager is already stopped).
        void show_menu(const std::int64_t chat_id, screen view, screen_show_options options = {}) {
            // Keys are callback_data: they must stay stable and fit Telegram's 1..64 byte limit. Visible text is
            // localised by the application and is not validated here.
            for (const auto& row : view.rows)
                for (const auto& button : row)
                    if (!screen_detail::valid_callback_key(button.key))
                        throw std::invalid_argument(
                            "screen_session_manager::show_menu: callback data must be 1..64 bytes");
            if (stopped_.load(std::memory_order_relaxed)) return;

            dispatch(chat_id,
                [chat_id, view = std::move(view), options = std::move(options)](
                    const std::shared_ptr<screen_session_manager>& self,
                    const std::shared_ptr<chat_state>& state) mutable {
                    if (is_inactive(self, state)) return;
                    const auto generation = ++state->next_generation;
                    state->latest_show_generation = generation;
                    // Wake a render sleeping in its replace delay: it is now stale and will drop itself at once.
                    if (state->delay_timer) state->delay_timer->cancel();

                    if (!state->queue.empty() && state->queue.back().kind == task_kind::render &&
                        state->queue.back().epoch == state->epoch) {
                        // The previous render has not started yet: show the latest screen instead of two screens.
                        // Reusing the slot keeps the queue compact and prevents the superseded screen from being sent.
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
                    self->start_worker(self, state, chat_id);
                });
        }

        // Deletes the live menu message of the chat (if one is shown). Safe to call repeatedly: the task is a no-op
        // when there is no live menu, and a failed deleteMessage (already deleted / too old) is ignored by the worker.
        // The task is queued in order with other operations, so it can be cancelled by reset() or dropped by stop().
        void delete_menu(const std::int64_t chat_id) {
            if (stopped_.load(std::memory_order_relaxed)) return;
            dispatch(chat_id, [chat_id](const std::shared_ptr<screen_session_manager>& self,
                                const std::shared_ptr<chat_state>& state) {
                if (is_inactive(self, state)) return;
                self->enqueue(state, task_kind::delete_menu);
                self->start_worker(self, state, chat_id);
            });
        }

        // Sends a text message serialized with the menu operations of the chat (so it keeps its order relative to
        // delete_menu/show_menu). The callback (if any) runs on the chat strand, gets every outcome and, when set,
        // replaces on_error for this message. A callback whose operation is dropped while queued or while in flight
        // by reset(), stop() or forget() is called with boost::asio::error::operation_aborted and a description
        // naming the call, so callers can tell cancellation from network/API failures.
        void send_message(const std::int64_t chat_id, std::string text, send_options options = {},
            api::message_cb callback = {}) {
            if (stopped_.load(std::memory_order_relaxed)) return;
            dispatch(chat_id,
                [chat_id, text = std::move(text), options = std::move(options),
                    callback = std::move(callback)](
                    const std::shared_ptr<screen_session_manager>& self,
                    const std::shared_ptr<chat_state>& state) mutable {
                    if (is_inactive(self, state)) {
                        deliver_cancelled(callback, "screen_session_manager: operation cancelled by stop()");
                        return;
                    }
                    task entry;
                    entry.kind = task_kind::send_message;
                    entry.epoch = state->epoch;
                    entry.text = std::move(text);
                    entry.send = std::move(options);
                    entry.message_callback = std::move(callback);
                    state->queue.push_back(std::move(entry));
                    self->start_worker(self, state, chat_id);
                });
        }

        // Deletes an arbitrary message of the chat (e.g. a stray user message) serialized with the UI operations.
        // Errors are ignored: the message may already be deleted or too old. The task does not touch the live menu
        // id, so the manager still knows about its own menu after deleting a user message.
        void delete_message(const std::int64_t chat_id, const std::int64_t message_id) {
            if (stopped_.load(std::memory_order_relaxed)) return;
            dispatch(chat_id, [chat_id, message_id](const std::shared_ptr<screen_session_manager>& self,
                                      const std::shared_ptr<chat_state>& state) {
                if (is_inactive(self, state)) return;
                task entry;
                entry.kind = task_kind::delete_message;
                entry.epoch = state->epoch;
                entry.message_id = message_id;
                state->queue.push_back(std::move(entry));
                self->start_worker(self, state, chat_id);
            });
        }

        // Restarts the screen state of the chat (for example on /start): cancels queued operations and an in-flight
        // render, deletes the live menu and starts a new epoch. Operations requested after reset belong to the new
        // epoch and keep their order.
        // Epoch mechanics: tasks carry the epoch in which they were queued. Incrementing epoch makes every cleared or
        // in-flight task stale; an in-flight render that completes its send after reset sees the mismatch and deletes
        // its orphan message itself. The network call itself is not cancelled (the api has no cancel), so operations
        // queued after reset wait behind the in-flight task, which is why new screens still keep their order.
        // Queued send_message() callbacks are invoked with operation_aborted; an already in-flight send_message()
        // still delivers its real result.
        void reset(const std::int64_t chat_id) {
            if (stopped_.load(std::memory_order_relaxed)) return;
            dispatch(chat_id, [chat_id](const std::shared_ptr<screen_session_manager>& self,
                               const std::shared_ptr<chat_state>& state) {
                ++state->epoch;
                cancel_queued_tasks(state, "screen_session_manager: operation cancelled by reset()");
                if (state->delay_timer) state->delay_timer->cancel();
                if (is_inactive(self, state)) return;
                self->enqueue(state, task_kind::delete_menu);
                self->start_worker(self, state, chat_id);
            });
        }

        // Stops the manager: after stop() returns no new or queued operation starts, pending delays are cancelled and
        // in-flight operations finish with their results, callbacks and errors suppressed (send_message callbacks
        // receive operation_aborted). The transports (api/http_client) stay owned by the caller.
        // The stopped_ flag is set synchronously under the state mutex; the per-chat flags are posted to the strands
        // (and strand tasks also check stopped_ directly), so the logical stop is immediate while in-flight HTTP calls
        // are only allowed to wind down. Callers must keep the executor and api alive until no work remains.
        void stop() {
            std::vector<std::pair<std::int64_t, std::shared_ptr<chat_state>>> states;
            {
                std::lock_guard lock(states_mutex_);
                if (stopped_.exchange(true)) return;
                states.reserve(states_.size());
                for (const auto& [id, state] : states_) states.emplace_back(id, state);
            }
            auto self = shared_from_this();
            for (const auto& [id, state] : states) {
                screen_detail::asio::post(state->strand, [self, state, chat_id = id] {
                    state->stopping = true;
                    ++state->epoch;
                    self->cancel_queued_tasks(state, "screen_session_manager: operation cancelled by stop()");
                    if (state->delay_timer) state->delay_timer->cancel();
                    state->menu_id.reset();
                    state->live_id.store(0, std::memory_order_relaxed);
                    if (state->forgetting && !state->worker_running) self->finalize_forget(state, chat_id);
                });
            }
        }

        // The id of the live menu message of the chat, if one is shown (thread-safe snapshot for tests/monitoring).
        // The id is cleared as soon as the manager starts deleting the menu, before the deleteMessage call completes,
        // and is set only after a successful send; a failed render therefore leaves std::nullopt.
        [[nodiscard]] std::optional<std::int64_t> live_message_id(const std::int64_t chat_id) const {
            const auto state = find_state(chat_id);
            if (!state) return std::nullopt;
            const auto id = state->live_id.load(std::memory_order_relaxed);
            if (id == 0) return std::nullopt;
            return id;
        }

        // Forgets the chat: cancels queued work (send_message callbacks get operation_aborted), deletes the live
        // menu and only then erases the per-chat state from the map. Operations requested after forget() while the
        // cleanup is still running are held in after_forget and re-dispatched, in order, onto a fresh state once the
        // old state has finished and been removed, so old deletes and new renders can never interleave across strands.
        void forget(const std::int64_t chat_id) {
            const auto state = find_state(chat_id);
            if (!state) return;
            auto self = shared_from_this();
            screen_detail::asio::post(state->strand, [self, state, chat_id] {
                if (state->erased || state->forgetting) return;
                state->forgetting = true;
                ++state->epoch;
                self->cancel_queued_tasks(state, "screen_session_manager: operation cancelled by forget()");
                if (state->delay_timer) state->delay_timer->cancel();
                if (is_inactive(self, state)) {
                    self->finalize_forget(state, chat_id);
                    return;
                }
                self->enqueue(state, task_kind::delete_menu);
                self->start_worker(self, state, chat_id);
            });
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

        // All fields except live_id are accessed only on strand. live_id mirrors menu_id atomically for the
        // thread-safe live_message_id() snapshot (0 means "no live menu").
        struct chat_state {
            explicit chat_state(const asio::any_io_executor& base)
                : strand(screen_detail::asio::make_strand(base)) {}

            screen_detail::asio::strand<screen_detail::asio::any_io_executor> strand;
            std::deque<task> queue;         // FIFO UI operations of the chat, executed one at a time by worker()
            bool worker_running {false};    // at most one worker coroutine per chat; cleared when the queue drains
            bool stopping {false};          // set by stop(); checked by all task lambdas, worker loops and render phases
            bool forgetting {false};        // set by forget(): work queued after it waits in after_forget
            bool erased {false};            // set once the state was removed from states_; means "reroute to a fresh state"
            std::uint64_t epoch {0};        // bumped by reset()/stop()/forget(); tasks from older epochs are skipped
            std::uint64_t next_generation {0};       // monotonically increasing id assigned to every show_menu()
            std::uint64_t latest_show_generation {0}; // generation of the newest show_menu(); stale renders give up
            std::optional<std::int64_t> menu_id;      // id of the live menu message, if one is currently shown
            std::atomic<std::int64_t> live_id {0};    // atomic mirror of menu_id for live_message_id() (0 = none)
            std::shared_ptr<screen_detail::asio::steady_timer> delay_timer; // reused replace delay, one per chat
            std::deque<std::function<void()>> after_forget; // operations awaiting the deferred forget() cleanup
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

        static bool is_inactive(const std::shared_ptr<screen_session_manager>& self,
            const std::shared_ptr<chat_state>& state) {
            return state->stopping || self->stopped_.load(std::memory_order_relaxed);
        }

        // Invokes a user message callback safely: exceptions thrown by it must not escape into strand handlers, the
        // worker or cancellation loops.
        static void invoke_message_callback(const api::message_cb& callback, const error& err, const message& msg) {
            if (!callback) return;
            try {
                callback(err, msg);
            } catch (...) {
            }
        }

        static void deliver_cancelled(const api::message_cb& callback, const char* reason) {
            invoke_message_callback(callback, screen_detail::cancelled_error(reason), message{});
        }

        // Must be called on the chat strand. Drops every queued task and notifies queued send_message callbacks with
        // operation_aborted, so callers never wait forever for an operation that was cancelled by reset/stop/forget.
        static void cancel_queued_tasks(const std::shared_ptr<chat_state>& state, const char* reason) {
            for (auto& entry : state->queue)
                if (entry.kind == task_kind::send_message && entry.message_callback)
                    deliver_cancelled(entry.message_callback, reason);
            state->queue.clear();
        }

        // Posts an operation to the chat strand and hides the forget() lifecycle from callers: if the state was
        // already erased the operation is routed to the current state, and if forget() is still cleaning up the
        // operation waits in after_forget until the old state is gone (so it starts a fresh state, after the delete).
        void dispatch(const std::int64_t chat_id,
            std::function<void(const std::shared_ptr<screen_session_manager>&, const std::shared_ptr<chat_state>&)>
                work) {
            if (stopped_.load(std::memory_order_relaxed)) return;
            const auto state = state_for(chat_id);
            auto self = shared_from_this();
            screen_detail::asio::post(state->strand,
                [self, state, chat_id, work = std::move(work)]() mutable {
                    if (state->erased) {
                        if (self->stopped_.load(std::memory_order_relaxed)) {
                            // Let the operation report cancellation through its own inactive-state path.
                            work(self, state);
                            return;
                        }
                        self->dispatch(chat_id, std::move(work));
                        return;
                    }
                    if (state->forgetting) {
                        state->after_forget.push_back(
                            [self, state, chat_id, work = std::move(work)]() mutable {
                                if (self->stopped_.load(std::memory_order_relaxed)) {
                                    // stop() arrived during forget cleanup: let the operation report cancellation
                                    work(self, state);
                                    return;
                                }
                                self->dispatch(chat_id, std::move(work));
                            });
                        return;
                    }
                    work(self, state);
                });
        }

        // Must be called on the chat strand. Removes the forgotten state from states_ and re-dispatches operations
        // that arrived while cleanup was in progress onto a freshly created state. The map lock is released before
        // running those callbacks (they call state_for()).
        void finalize_forget(const std::shared_ptr<chat_state>& state, const std::int64_t chat_id) {
            if (state->erased) return;
            state->erased = true;
            {
                std::lock_guard lock(states_mutex_);
                const auto it = states_.find(chat_id);
                if (it != states_.end() && it->second == state) states_.erase(it);
            }
            auto pending = std::move(state->after_forget);
            state->after_forget.clear();
            for (auto& operation : pending) operation();
        }

        // Must be called on the chat strand. Stamps the new task with the current epoch so a later reset() can tell it
        // apart from tasks queued in the new epoch.
        void enqueue(const std::shared_ptr<chat_state>& state, const task_kind kind) {
            task entry;
            entry.kind = kind;
            entry.epoch = state->epoch;
            state->queue.push_back(std::move(entry));
        }

        // Must be called on the chat strand. Lazily spawns the worker coroutine when there is work and no worker is
        // currently draining the queue; the worker itself clears worker_running when it finishes the queue, so the
        // next enqueue spawns a new one. A task that arrives while the worker is suspended in an API call is simply
        // pushed into the queue and picked up by the running loop.
        void start_worker(const std::shared_ptr<screen_session_manager>& self,
            const std::shared_ptr<chat_state>& state, const std::int64_t chat_id) {
            if (state->worker_running || is_inactive(self, state) || state->queue.empty()) return;
            state->worker_running = true;
            screen_detail::asio::co_spawn(state->strand, worker(self, state, chat_id),
                screen_detail::asio::detached);
        }

        // Serializes the chat's UI operations: takes them from the FIFO queue one by one, skips stale epochs and keeps
        // running even if an operation throws unexpectedly (expected API failures are converted to errors inside
        // execute()/render()). Runs on the chat strand, so no other task handler can touch the queue concurrently.
        // When the queue drains after forget(), finalize_forget() removes the state and reruns deferred operations.
        static screen_detail::asio::awaitable<void> worker(std::shared_ptr<screen_session_manager> self,
            std::shared_ptr<chat_state> state, const std::int64_t chat_id) {
            while (!is_inactive(self, state) && !state->queue.empty()) {
                task current = std::move(state->queue.front());
                state->queue.pop_front();
                // A task queued before reset() belongs to an older epoch and must not reach the Bot API
                if (current.epoch != state->epoch) continue;
                const bool has_message_callback =
                    current.kind == task_kind::send_message && static_cast<bool>(current.message_callback);
                api::message_cb message_callback =
                    has_message_callback ? current.message_callback : api::message_cb {};
                try {
                    co_await execute(self, state, chat_id, std::move(current));
                } catch (const std::exception& exception) {
                    report_internal_exception(self, state, message_callback, exception.what());
                } catch (...) {
                    report_internal_exception(self, state, message_callback, "unknown exception");
                }
            }
            state->worker_running = false;
            if (state->forgetting && state->queue.empty()) self->finalize_forget(state, chat_id);
        }

        // Keeps the worker alive on an unexpected exception and makes sure a send_message callback is not lost
        static void report_internal_exception(const std::shared_ptr<screen_session_manager>& self,
            const std::shared_ptr<chat_state>& state, const api::message_cb& callback, const char* what) {
            if (is_inactive(self, state)) return;
            error err;
            err.code = make_error_code(errc::internal_error);
            err.description = std::string("screen_session_manager: internal error: ") + what;
            if (callback) invoke_message_callback(callback, err, message{});
            else self->report_error(err);
        }

        // Dispatches one task to its handler. The switch is exhaustive for task_kind; each handler owns its own
        // error policy (report_error vs. callback vs. silent ignore).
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
                    if (is_inactive(self, state)) {
                        // stop() was called while the request was in flight: report cancellation to the callback
                        if (current.message_callback)
                            deliver_cancelled(current.message_callback,
                                "screen_session_manager: operation cancelled by stop()");
                        co_return;
                    }
                    if (current.message_callback)
                        invoke_message_callback(current.message_callback, result, sent);
                    else if (result)
                        self->report_error(result);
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

        // Deletes the tracked live menu message, if any. The state is cleared before the API call: even if Telegram
        // rejects the delete (already removed / too old), the manager must not try to delete the same id again. The
        // error is intentionally swallowed because the user no longer needs that menu either way.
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

        // Renders one screen in ordered phases:
        //   1. delete the previous live menu (if any);
        //   2. wait the replace delay (per-show override or manager default) so the deleted message does not flash;
        //   3. give up if the manager was stopped/reset or a newer show_menu() superseded this generation;
        //   4. build the keyboard from buttons (or clear reply_markup for a prompt) and send the message;
        //   5. remember the new message id, or delete the orphan if reset() happened while send was in flight.
        // Any API error of the send is reported through on_error unless the manager was stopped or reset meanwhile.
        // Executed on the chat strand with a fresh task copy, so the queue slot is already free for newer operations.
        static screen_detail::asio::awaitable<void> render(const std::shared_ptr<screen_session_manager>& self,
            const std::shared_ptr<chat_state>& state, const std::int64_t chat_id, task current) {
            co_await delete_live_menu(self, state, chat_id);
            if (is_inactive(self, state) || current.epoch != state->epoch) co_return;
            // Superseded before the delay even starts: skip the wait, the newer render will send the latest screen.
            if (state->latest_show_generation != current.generation) co_return;

            const auto delay = current.options.replace_delay.value_or(self->options_.replace_delay);
            if (delay.count() > 0) {
                // One reusable timer per chat: the strand guarantees renders of the same chat never wait concurrently.
                if (!state->delay_timer)
                    state->delay_timer = std::make_shared<screen_detail::asio::steady_timer>(state->strand);
                state->delay_timer->expires_after(delay);
                boost::system::error_code ec;
                co_await state->delay_timer->async_wait(
                    screen_detail::asio::redirect_error(screen_detail::asio::use_awaitable, ec));
                // cancel() from reset()/stop()/forget() wakes the wait with an error; re-check the flags because the
                // timer could also expire normally right before reset()/stop() ran.
                if (is_inactive(self, state) || current.epoch != state->epoch) co_return;
            }

            // A newer show_menu arrived while waiting: do not send the stale screen. show_menu() cancels delay_timer
            // to wake this render immediately, so the newer render pays its own delay only once. The newer render task
            // (or the coalesced one) sends the latest screen in its turn; the old menu was already deleted above.
            if (state->latest_show_generation != current.generation) co_return;

            send_options options = current.options.message;
            if (current.view.has_buttons()) {
                // Empty rows are skipped; every button keeps its stable key as callback_data while the label is free
                // to be localised. reply_markup is always derived from the screen, never taken from screen_show_options.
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
                if (is_inactive(self, state) || current.epoch != state->epoch) {
                    // reset()/stop()/forget() happened while the send was in flight: remove the orphan menu message.
                    // The deletion is best-effort and errors are ignored; the stale screen is never recorded as live.
                    try {
                        co_await self->client_.delete_message(chat_id, sent.message_id);
                    } catch (const error_exception&) {
                    }
                    co_return;
                }
                // Publish the new id only after both checks passed, so live_message_id() never reports a stale screen
                state->menu_id = sent.message_id;
                state->live_id.store(sent.message_id, std::memory_order_relaxed);
            } catch (const error_exception& exception) {
                // A failure of a stale render is not interesting for the application: the newer screen will retry
                if (!is_inactive(self, state) && current.epoch == state->epoch)
                    self->report_error(exception.details());
            }
        }

        // Delivers an API error to the user's on_error handler on the chat strand; user exceptions must not unwind into
        // the coroutine frame or the worker loop, so they are ignored. Without a handler errors are silently dropped.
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
