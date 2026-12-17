// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Simple conversation helper: asks the next message of a chat and routes it to a one-shot handler.
//
// The manager attaches a middleware to the bot. While a chat is waiting for an answer, the next non-command
// message of that chat is given to the handler instead of the usual handlers; commands still reach on_command so
// the user can always /start or /cancel.

#ifndef ASHPRENGER_TELEGRAM_DIALOG_HPP
#define ASHPRENGER_TELEGRAM_DIALOG_HPP

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "api.hpp"
#include "bot.hpp"

namespace ashprenger::telegram {

    // Manager of one-shot conversations. Create with dialog_manager::create(), attach() to the bot and call ask()
    // where the next message of the chat should be handled by a dedicated callback.
    class dialog_manager : public std::enable_shared_from_this<dialog_manager> {
    public:
        using handler = std::function<void(const message_context&)>;
        using clock = std::chrono::steady_clock;

        // default_ttl is used by ask() when its ttl argument is zero; 0 keeps the default (5 minutes)
        static std::shared_ptr<dialog_manager> create(const std::chrono::milliseconds default_ttl = std::chrono::milliseconds(300000)) {
            return std::shared_ptr<dialog_manager>(new dialog_manager(default_ttl));
        }

        // Registers the middleware in the bot; returns the subscription id (for bot->off). Call before polling.
        bot::subscription_id attach(const std::shared_ptr<bot>& my_bot) {
            if (!my_bot) throw std::invalid_argument("dialog_manager::attach: bot is null");
            api_ = my_bot->api_client();
            bot_ = my_bot;
            auto self = shared_from_this();
            subscription_ = my_bot->use([self](middleware_context& context, const std::function<void()>& next) {
                self->middleware(context, next);
            });
            return subscription_;
        }

        // Sends the prompt (if not empty) and calls next for the next non-command message of the chat
        void ask(const std::int64_t chat_id, std::string prompt, handler next,
            const std::chrono::milliseconds ttl = std::chrono::milliseconds(0),
            api::message_cb prompt_callback = {}) {
            if (!next) throw std::invalid_argument("dialog_manager::ask: handler is null");
            const auto effective_ttl = ttl.count() > 0 ? ttl : default_ttl_;
            {
                std::lock_guard lock(mutex_);
                const auto now = clock::now();
                if (dialogs_.size() >= 256 && now >= next_cleanup_) {
                    purge_expired_locked(now);
                    next_cleanup_ = now + std::chrono::seconds(5);
                }
                dialogs_[chat_id] = pending_dialog {std::move(next), now + effective_ttl};
            }
            std::shared_ptr<api> tg;
            {
                std::lock_guard lock(mutex_);
                tg = api_;
            }
            if (tg && !prompt.empty()) tg->send_message(chat_id, std::move(prompt), send_options{},
                std::move(prompt_callback));
        }

        // Same as ask(chat_id, ...), but sends the prompt as a reply to the current message
        void ask(const message_context& ctx, std::string prompt, handler next,
            const std::chrono::milliseconds ttl = std::chrono::milliseconds(0),
            api::message_cb prompt_callback = {}) {
            if (!next) throw std::invalid_argument("dialog_manager::ask: handler is null");
            const auto effective_ttl = ttl.count() > 0 ? ttl : default_ttl_;
            {
                std::lock_guard lock(mutex_);
                const auto now = clock::now();
                if (dialogs_.size() >= 256 && now >= next_cleanup_) {
                    purge_expired_locked(now);
                    next_cleanup_ = now + std::chrono::seconds(5);
                }
                dialogs_[ctx.chat_id()] = pending_dialog {std::move(next), now + effective_ttl};
            }
            if (!prompt.empty()) ctx.reply(std::move(prompt), send_options{}, std::move(prompt_callback));
        }

        // true while the chat has an unexpired pending dialog
        [[nodiscard]] bool waiting(const std::int64_t chat_id) const {
            std::lock_guard lock(mutex_);
            const auto it = dialogs_.find(chat_id);
            if (it == dialogs_.end()) return false;
            if (it->second.expires <= clock::now()) {
                dialogs_.erase(it);
                return false;
            }
            return true;
        }

        // Cancels the dialog of the chat
        void cancel(const std::int64_t chat_id) {
            std::lock_guard lock(mutex_);
            dialogs_.erase(chat_id);
        }

        // Cancels all dialogs
        void clear() {
            std::lock_guard lock(mutex_);
            dialogs_.clear();
        }

        // Number of active (not expired) dialogs; expired ones are erased
        [[nodiscard]] std::size_t size() const {
            std::lock_guard lock(mutex_);
            purge_expired_locked(clock::now());
            return dialogs_.size();
        }

        // The Bot API client captured by attach()
        [[nodiscard]] std::shared_ptr<api> api_client() const {
            std::lock_guard lock(mutex_);
            return api_;
        }

    private:
        explicit dialog_manager(const std::chrono::milliseconds default_ttl)
            : default_ttl_(default_ttl.count() > 0 ? default_ttl : std::chrono::milliseconds(300000)) {}

        struct pending_dialog {
            handler next;
            clock::time_point expires;
        };

        void purge_expired_locked(const clock::time_point now) const {
            for (auto it = dialogs_.begin(); it != dialogs_.end();) {
                if (it->second.expires <= now) it = dialogs_.erase(it);
                else ++it;
            }
        }

        // Middleware body: commands and updates without a message go to the normal handlers; a pending chat gets its
        // one-shot callback and the dialog is removed before the callback runs
        void middleware(middleware_context& context, const std::function<void()>& next) {
            if (!context.msg) {
                next();
                return;
            }
            if (context.msg->text && !context.msg->text->empty() && context.msg->text->front() == '/') {
                next();
                return;
            }
            handler callback;
            {
                std::lock_guard lock(mutex_);
                const auto it = dialogs_.find(context.msg->chat.id);
                if (it == dialogs_.end()) {
                    next();
                    return;
                }
                if (it->second.expires <= clock::now()) {
                    dialogs_.erase(it);
                    next();
                    return;
                }
                callback = std::move(it->second.next);
                dialogs_.erase(it);
            }
            message_context message_ctx {context.source, *context.msg, api_};
            callback(message_ctx);
        }

        mutable std::mutex mutex_;
        std::chrono::milliseconds default_ttl_;
        mutable std::map<std::int64_t, pending_dialog> dialogs_;
        clock::time_point next_cleanup_ {clock::time_point::min()};
        std::shared_ptr<api> api_;
        std::weak_ptr<bot> bot_;
        bot::subscription_id subscription_ {0};
    };

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_DIALOG_HPP
