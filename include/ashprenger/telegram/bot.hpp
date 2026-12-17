// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Router/dispatcher of updates and the long polling loop on top of api. Handlers are called on the strand of the bot
// in the order the updates arrive. Webhook mode attaches the same dispatcher to an http_server.

#ifndef ASHPRENGER_TELEGRAM_BOT_HPP
#define ASHPRENGER_TELEGRAM_BOT_HPP

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>

#include "api.hpp"
#include "http_server.hpp"
#include "l10n.hpp"
#include "types.hpp"

namespace ashprenger::telegram {

    // What a message handler sees. The references are valid during the call; message_copy()/update_copy() keep an
    // owning copy for later asynchronous work.
    struct message_context {
        const update& source;
        const message& msg;
        std::shared_ptr<api> tg;

        void reply(std::string text, send_options options = {}, api::message_cb callback = {}) const {
            if (tg) tg->send_message(msg.chat.id, std::move(text), std::move(options), std::move(callback));
        }
        void reply_html(std::string text, send_options options = {}, api::message_cb callback = {}) const {
            options.parse_mode = "HTML";
            reply(std::move(text), std::move(options), std::move(callback));
        }
        void reply_markdown(std::string text, send_options options = {}, api::message_cb callback = {}) const {
            options.parse_mode = "MarkdownV2";
            reply(std::move(text), std::move(options), std::move(callback));
        }
        void edit_text(std::string text, send_options options = {}, api::result_cb callback = {}) const {
            if (tg) tg->edit_message_text(msg.chat.id, msg.message_id, std::move(text), std::move(options),
                std::move(callback));
        }
        void delete_message(api::bool_cb callback = {}) const {
            if (tg) tg->delete_message(msg.chat.id, msg.message_id, std::move(callback));
        }
        void typing(api::bool_cb callback = {}) const {
            if (tg) tg->send_chat_action(msg.chat.id, "typing", std::move(callback));
        }
        // Sends a message with an inline or reply keyboard button that opens a Telegram Mini App
        void send_mini_app_button(std::string prompt, std::string button_text, std::string url,
            const bool as_reply_keyboard = false, send_options options = {}, api::message_cb callback = {}) const {
            if (as_reply_keyboard) {
                reply_keyboard_markup keyboard;
                keyboard.add_row({keyboard_button::mini_app(button_text, url)});
                options.reply_markup = keyboard.to_json();
            } else {
                inline_keyboard_markup keyboard;
                keyboard.add_row({inline_keyboard_button::mini_app(button_text, url)});
                options.reply_markup = keyboard.to_json();
            }
            reply(std::move(prompt), std::move(options), std::move(callback));
        }

        [[nodiscard]] std::int64_t chat_id() const noexcept { return msg.chat.id; }
        [[nodiscard]] std::int64_t user_id() const noexcept { return msg.from ? msg.from->id : 0; }
        [[nodiscard]] bool is_private() const noexcept { return msg.is_private(); }
        [[nodiscard]] std::string text() const { return msg.text_or_empty(); }
        [[nodiscard]] std::shared_ptr<const message> message_copy() const {
            return std::make_shared<const message>(msg);
        }
        [[nodiscard]] std::shared_ptr<const update> update_copy() const {
            return std::make_shared<const update>(source);
        }
        [[nodiscard]] std::string_view language_code() const {
            if (msg.from && msg.from->language_code) return *msg.from->language_code;
            return {};
        }
        [[nodiscard]] std::string tr(const l10n::catalog& catalog, const std::string_view key) const {
            return catalog.tr(language_code(), key);
        }
        [[nodiscard]] std::string tr(const l10n::catalog& catalog, const std::string_view key,
            const std::initializer_list<std::pair<std::string_view, std::string_view>> args) const {
            return catalog.tr(language_code(), key, args);
        }
    };

    // What a callback query handler (inline keyboard click) sees
    struct callback_context {
        const update& source;
        const callback_query& query;
        std::shared_ptr<api> tg;

        // answerCallbackQuery: text is shown as a toast, show_alert as a modal dialog
        void answer(std::string text = {}, const bool show_alert = false, api::bool_cb callback = {}) const {
            if (tg) tg->answer_callback_query(query.id, std::move(text), show_alert, {}, 0, std::move(callback));
        }
        // Shortcut for answer(text, false): a temporary notification at the top of the screen
        void answer_toast(std::string text = {}, api::bool_cb callback = {}) const {
            answer(std::move(text), false, std::move(callback));
        }
        // Shortcut for answer(text, true): a modal dialog the user must confirm
        void answer_alert(std::string text, api::bool_cb callback = {}) const {
            answer(std::move(text), true, std::move(callback));
        }
        // Edits the message of the button: by chat/message_id or by inline_message_id for inline messages
        void edit_text(std::string text, send_options options = {}, api::result_cb callback = {}) const {
            if (!tg) return;
            if (query.message) {
                tg->edit_message_text(query.message->chat.id, query.message->message_id, std::move(text),
                    std::move(options), std::move(callback));
                return;
            }
            if (!query.inline_message_id) return;
            json::object params;
            params.set("inline_message_id", *query.inline_message_id).set("text", std::move(text));
            if (options.parse_mode) params.set("parse_mode", *options.parse_mode);
            if (options.disable_web_page_preview) params.set("disable_web_page_preview", *options.disable_web_page_preview);
            if (options.reply_markup) params.set("reply_markup", *options.reply_markup);
            for (const auto& [key, value] : options.extra) params.insert_or_assign(key, value);
            tg->async_call("editMessageText", std::move(params), std::move(callback));
        }
        // Deletes the message of the button (when it is a normal chat message)
        void delete_message(api::bool_cb callback = {}) const {
            if (tg && query.message) tg->delete_message(query.message->chat.id, query.message->message_id, std::move(callback));
        }
        // Shows the typing indicator in the chat of the message
        void typing(api::bool_cb callback = {}) const {
            if (tg && query.message) tg->send_chat_action(query.message->chat.id, "typing", std::move(callback));
        }

        // Chat of the message (0 for inline messages); user who pressed the button; callback_data ("" if absent)
        [[nodiscard]] std::int64_t chat_id() const noexcept { return query.message ? query.message->chat.id : 0; }
        [[nodiscard]] std::int64_t user_id() const noexcept { return query.from.id; }
        [[nodiscard]] std::string data() const { return query.data.value_or(""); }
        [[nodiscard]] std::shared_ptr<const update> update_copy() const {
            return std::make_shared<const update>(source);
        }
        [[nodiscard]] std::shared_ptr<const message> message_copy() const {
            if (!query.message) return nullptr;
            return std::make_shared<const message>(*query.message);
        }
        [[nodiscard]] std::string_view language_code() const {
            if (query.from.language_code) return *query.from.language_code;
            return {};
        }
        [[nodiscard]] std::string tr(const l10n::catalog& catalog, const std::string_view key) const {
            return catalog.tr(language_code(), key);
        }
        [[nodiscard]] std::string tr(const l10n::catalog& catalog, const std::string_view key,
            const std::initializer_list<std::pair<std::string_view, std::string_view>> args) const {
            return catalog.tr(language_code(), key, args);
        }
    };

    // What an inline query handler sees
    struct inline_context {
        const update& source;
        const inline_query& query;
        std::shared_ptr<api> tg;

        // answerInlineQuery with the built InlineQueryResult objects; empty results close the inline list
        void answer(json::array results, const int cache_time = 0, const bool is_personal = false,
            std::string next_offset = {}, api::result_cb callback = {}) const {
            if (tg) tg->answer_inline_query(query.id, std::move(results), cache_time, is_personal,
                std::move(next_offset), std::move(callback));
        }
        // Author of the query and owning copies for asynchronous work
        [[nodiscard]] std::int64_t user_id() const noexcept { return query.from.id; }
        [[nodiscard]] std::shared_ptr<const update> update_copy() const {
            return std::make_shared<const update>(source);
        }
        [[nodiscard]] std::shared_ptr<const inline_query> query_copy() const {
            return std::make_shared<const inline_query>(query);
        }
        [[nodiscard]] std::string_view language_code() const {
            if (query.from.language_code) return *query.from.language_code;
            return {};
        }
        [[nodiscard]] std::string tr(const l10n::catalog& catalog, const std::string_view key) const {
            return catalog.tr(language_code(), key);
        }
    };

    // What a web_app_data handler sees: data sent by a Mini App through Telegram.WebApp.sendData or a reply keyboard
    // web_app button
    struct web_app_context {
        const update& source;
        const message& msg;
        const web_app_data& data;
        std::shared_ptr<api> tg;

        // Sends a message to the chat of the Mini App button (plain, HTML or MarkdownV2)
        void reply(std::string text, send_options options = {}, api::message_cb callback = {}) const {
            if (tg) tg->send_message(msg.chat.id, std::move(text), std::move(options), std::move(callback));
        }
        void reply_html(std::string text, send_options options = {}, api::message_cb callback = {}) const {
            options.parse_mode = "HTML";
            reply(std::move(text), std::move(options), std::move(callback));
        }
        void reply_markdown(std::string text, send_options options = {}, api::message_cb callback = {}) const {
            options.parse_mode = "MarkdownV2";
            reply(std::move(text), std::move(options), std::move(callback));
        }
        // Deletes the web_app_data message and shows the typing indicator
        void delete_message(api::bool_cb callback = {}) const {
            if (tg) tg->delete_message(msg.chat.id, msg.message_id, std::move(callback));
        }
        void typing(api::bool_cb callback = {}) const {
            if (tg) tg->send_chat_action(msg.chat.id, "typing", std::move(callback));
        }
        // Sends a message with a button that opens the Mini App again (inline or reply keyboard)
        void send_mini_app_button(std::string prompt, std::string button_text, std::string url,
            const bool as_reply_keyboard = false, send_options options = {}, api::message_cb callback = {}) const {
            if (as_reply_keyboard) {
                reply_keyboard_markup keyboard;
                keyboard.add_row({keyboard_button::mini_app(button_text, url)});
                options.reply_markup = keyboard.to_json();
            } else {
                inline_keyboard_markup keyboard;
                keyboard.add_row({inline_keyboard_button::mini_app(button_text, url)});
                options.reply_markup = keyboard.to_json();
            }
            reply(std::move(prompt), std::move(options), std::move(callback));
        }

        // Chat and sender of the message; payload()/text() return the data string sent by the Mini App
        [[nodiscard]] std::int64_t chat_id() const noexcept { return msg.chat.id; }
        [[nodiscard]] std::int64_t user_id() const noexcept { return msg.from ? msg.from->id : 0; }
        [[nodiscard]] std::string payload() const { return data.data; }
        [[nodiscard]] std::string text() const { return data.data; }
        [[nodiscard]] std::shared_ptr<const message> message_copy() const {
            return std::make_shared<const message>(msg);
        }
        [[nodiscard]] std::shared_ptr<const update> update_copy() const {
            return std::make_shared<const update>(source);
        }
        [[nodiscard]] std::string_view language_code() const {
            if (msg.from && msg.from->language_code) return *msg.from->language_code;
            return {};
        }
        [[nodiscard]] std::string tr(const l10n::catalog& catalog, const std::string_view key) const {
            return catalog.tr(language_code(), key);
        }
    };

    // A middleware runs on the strand of the bot before the handler routing. Call next() to continue to the next
    // middleware/route, or do not call it to consume the update (rate limit, dialog, logging, ...). next() must be
    // called synchronously.
    // What a middleware sees: the update and, according to its kind, the message/callback/inline/web_app_data plus
    // the Bot API client
    struct middleware_context {
        const update& source;
        const message* msg;
        const callback_query* query;
        const inline_query* inline_query;
        const web_app_data* web_app_data;
        api& tg;
    };

    using middleware = std::function<void(middleware_context&, const std::function<void()>& next)>;

    // Long polling parameters: the getUpdates options plus the exponential retry backoff between failed polls
    struct polling_options {
        get_updates_options updates;
        std::chrono::milliseconds retry_min {1000};
        std::chrono::milliseconds retry_max {30000};
    };

    // Dispatcher of incoming updates and the long polling loop. Handlers are registered before polling or webhook
    // attachment; every handler runs on the strand of the bot in update order and exceptions are reported to
    // on_handler_error instead of escaping. Same handlers work for long polling and webhook updates.
    class bot : public std::enable_shared_from_this<bot> {
    public:
        // Handlers take the context of the update; subscription_id is returned by on_*/add_*/use and passed to off()
        using subscription_id = std::uint64_t;
        using command_handler = std::function<void(const message_context&, const std::vector<std::string>&)>;
        using message_handler = std::function<void(const message_context&)>;
        using callback_query_handler = std::function<void(const callback_context&)>;
        using inline_query_handler = std::function<void(const inline_context&)>;
        using web_app_data_handler = std::function<void(const web_app_context&)>;
        using update_handler = std::function<void(const update&, api&)>;
        using error_handler = std::function<void(const error&)>;
        using exception_handler = std::function<void(const std::string&)>;

        // Creates a bot with its own API client (token and options), or reuses an existing api (e.g. a mock one)
        static std::shared_ptr<bot> create(asio::any_io_executor executor, std::string token,            api_options options = {}) {
            auto client = api::create(executor, std::move(token), std::move(options));
            return create(std::move(executor), std::move(client));
        }

        static std::shared_ptr<bot> create(asio::any_io_executor executor, std::shared_ptr<api> tg) {
            if (!tg) throw std::invalid_argument("bot: api is null");
            return std::shared_ptr<bot>(new bot(std::move(executor), std::move(tg)));
        }

        virtual ~bot() = default;

        [[nodiscard]] const std::shared_ptr<api>& api_client() const { return api_; }
        [[nodiscard]] asio::any_io_executor get_executor() const { return strand_; }

        // The user name of the bot (without '@'), used to ignore "/command@OtherBot" of other bots in groups
        void set_username(std::string username) {
            if (!username.empty() && username.front() == '@') username.erase(username.begin());
            std::lock_guard lock(registry_mutex_);
            username_ = detail::to_lower_ascii(std::move(username));
        }

        // ---------------------------------------------------------------- handlers (register before polling/webhook)
        // The main handler kinds: commands, text, any message, callback queries, inline queries, web_app_data, errors
        // on_command replaces handlers of the command (kept compatible with the original API); add_command appends.
        subscription_id on_command(std::string_view command, command_handler handler) {
            return replace_command(command, std::nullopt, std::move(handler));
        }

        // Same with the description published by set_commands_from_handlers()
        subscription_id on_command(std::string_view command, std::string description, command_handler handler) {
            return replace_command(command, std::move(description), std::move(handler));
        }

        subscription_id add_command(std::string_view command, command_handler handler,
            std::string description = {}) {
            const auto name = normalize_command(command);
            std::lock_guard lock(registry_mutex_);
            const auto id = next_id();
            commands_[name].push_back(command_entry {id, std::move(handler)});
            if (!description.empty()) command_descriptions_[name] = std::move(description);
            return id;
        }

        std::vector<subscription_id> on_command(std::initializer_list<std::string_view> commands,
            command_handler handler) {
            std::vector<subscription_id> ids;
            for (const auto name : commands) ids.push_back(on_command(name, handler));
            return ids;
        }

        // Messages with text that no command handler has taken
        subscription_id on_text(message_handler handler) {
            std::lock_guard lock(registry_mutex_);
            on_text_ = std::move(handler);
            on_text_id_ = next_id();
            return on_text_id_;
        }
        // Messages that no specific handler has taken (photos, stickers, unknown commands without on_text...)
        subscription_id on_message(message_handler handler) {
            std::lock_guard lock(registry_mutex_);
            on_message_ = std::move(handler);
            on_message_id_ = next_id();
            return on_message_id_;
        }
        // Data sent by a Mini App (reply keyboard web_app button or Telegram.WebApp.sendData)
        subscription_id on_web_app_data(web_app_data_handler handler) {
            std::lock_guard lock(registry_mutex_);
            on_web_app_data_ = std::move(handler);
            on_web_app_id_ = next_id();
            return on_web_app_id_;
        }
        // Any callback query (used when no on_callback*/ filter matched)
        subscription_id on_callback_query(callback_query_handler handler) {
            std::lock_guard lock(registry_mutex_);
            on_callback_query_ = std::move(handler);
            on_callback_query_id_ = next_id();
            return on_callback_query_id_;
        }
        // Inline mode queries
        subscription_id on_inline_query(inline_query_handler handler) {
            std::lock_guard lock(registry_mutex_);
            on_inline_query_ = std::move(handler);
            on_inline_query_id_ = next_id();
            return on_inline_query_id_;
        }
        // Chosen inline result and pre-checkout query (payment confirmation)
        subscription_id on_chosen_inline_result(std::function<void(const chosen_inline_result&, api&)> handler) {
            std::lock_guard lock(registry_mutex_);
            on_chosen_inline_result_ = std::move(handler);
            on_chosen_inline_result_id_ = next_id();
            return on_chosen_inline_result_id_;
        }
        subscription_id on_pre_checkout_query(std::function<void(const pre_checkout_query&, api&)> handler) {
            std::lock_guard lock(registry_mutex_);
            on_pre_checkout_query_ = std::move(handler);
            on_pre_checkout_query_id_ = next_id();
            return on_pre_checkout_query_id_;
        }
        // Called for every update before the specific handler (logging, metrics)
        subscription_id on_update(update_handler handler) {
            std::lock_guard lock(registry_mutex_);
            on_update_ = std::move(handler);
            on_update_id_ = next_id();
            return on_update_id_;
        }
        // Polling errors and handler exceptions
        subscription_id on_polling_error(error_handler handler) {
            std::lock_guard lock(registry_mutex_);
            on_polling_error_ = std::move(handler);
            on_polling_error_id_ = next_id();
            return on_polling_error_id_;
        }
        subscription_id on_handler_error(exception_handler handler) {
            std::lock_guard lock(registry_mutex_);
            on_handler_error_ = std::move(handler);
            on_handler_error_id_ = next_id();
            return on_handler_error_id_;
        }

        // ---------------------------------------------------------------- callback routing
        // Filtered callback query handlers run before the general on_callback_query; exact/prefix/regex match data.
        subscription_id on_callback(const std::string_view data, callback_query_handler handler) {
            return add_callback_filter(callback_match::exact, std::string(data), std::nullopt, std::move(handler));
        }
        subscription_id on_callback_prefix(const std::string_view prefix, callback_query_handler handler) {
            return add_callback_filter(callback_match::prefix, std::string(prefix), std::nullopt, std::move(handler));
        }
        subscription_id on_callback_regex(const std::string& pattern, callback_query_handler handler) {
            std::regex expression;
            try {
                expression = std::regex(pattern);
            } catch (const std::regex_error& exception) {
                throw std::invalid_argument(std::string("bot::on_callback_regex: ") + exception.what());
            }
            return add_callback_filter(callback_match::regex, pattern, std::move(expression), std::move(handler));
        }

        // Middleware chain (logging, rate limit, dialogs, ...). Runs before on_update and routing.
        subscription_id use(middleware handler) {
            std::lock_guard lock(registry_mutex_);
            const auto id = next_id();
            middlewares_.push_back(middleware_entry {id, std::move(handler)});
            return id;
        }

        // Removes a handler registered by any on_*/add_*/use method
        bool off(const subscription_id id) {
            if (id == 0) return false;
            std::lock_guard lock(registry_mutex_);
            bool removed = false;
            for (auto it = commands_.begin(); it != commands_.end();) {
                auto& entries = it->second;
                const auto before = entries.size();
                std::erase_if(entries, [id](const command_entry& entry) { return entry.id == id; });
                if (entries.size() != before) removed = true;
                if (entries.empty()) {
                    const auto name = it->first;
                    it = commands_.erase(it);
                    command_descriptions_.erase(name);
                } else {
                    ++it;
                }
            }
            const auto erase_filters = [&] {
                const auto before = callback_filters_.size();
                std::erase_if(callback_filters_, [id](const std::shared_ptr<callback_filter>& filter) {
                    return filter->id == id;
                });
                if (callback_filters_.size() != before) removed = true;
            };
            erase_filters();
            const auto clear_single = [&](subscription_id& stored, auto& handler) {
                if (stored == id) {
                    stored = 0;
                    handler = {};
                    removed = true;
                }
            };
            clear_single(on_text_id_, on_text_);
            clear_single(on_message_id_, on_message_);
            clear_single(on_web_app_id_, on_web_app_data_);
            clear_single(on_callback_query_id_, on_callback_query_);
            clear_single(on_inline_query_id_, on_inline_query_);
            clear_single(on_chosen_inline_result_id_, on_chosen_inline_result_);
            clear_single(on_pre_checkout_query_id_, on_pre_checkout_query_);
            clear_single(on_update_id_, on_update_);
            clear_single(on_polling_error_id_, on_polling_error_);
            clear_single(on_handler_error_id_, on_handler_error_);
            const auto before_mw = middlewares_.size();
            std::erase_if(middlewares_, [id](const middleware_entry& entry) { return entry.id == id; });
            if (middlewares_.size() != before_mw) removed = true;
            return removed;
        }

        // ---------------------------------------------------------------- commands and menu helpers
        // Publishes the command list to Telegram (setMyCommands); callback receives the API result
        void set_commands(const std::vector<bot_command>& commands, std::string language_code = {},
            api::bool_cb callback = {}) {
            auto self = shared_from_this();
            api_->set_my_commands(commands, std::move(language_code), std::nullopt,
                [this, self, callback = std::move(callback)](const error& err, bool ok) mutable {
                    asio::post(strand_, [this, self, err, ok, callback = std::move(callback)]() mutable {
                        if (err) report_api_error(err);
                        guarded("callback", [&] { if (callback) callback(err, ok); });
                    });
                });
        }

        void set_commands(std::initializer_list<std::pair<std::string_view, std::string_view>> commands,
            const std::string& language_code = {}, api::bool_cb callback = {}) {
            std::vector<bot_command> list;
            list.reserve(commands.size());
            for (const auto& [command, description] : commands)
                list.push_back(bot_command {std::string(command), std::string(description)});
            set_commands(list, language_code, std::move(callback));
        }

        // Publishes the descriptions given to on_command(name, description, handler) / add_command(..., description)
        void set_commands_from_handlers(std::string language_code = {}, api::bool_cb callback = {}) {
            std::vector<bot_command> list;
            {
                std::lock_guard lock(registry_mutex_);
                for (const auto& [name, description] : command_descriptions_)
                    if (!description.empty()) list.push_back(bot_command {name, description});
            }
            set_commands(list, std::move(language_code), std::move(callback));
        }

        void set_mini_app_menu(std::string text, std::string url, api::bool_cb callback = {}) {
            auto self = shared_from_this();
            menu_button_web_app menu {std::move(text), {std::move(url)}};
            api_->set_chat_menu_button(menu.to_json(),
                [this, self, callback = std::move(callback)](const error& err, bool ok) mutable {
                    asio::post(strand_, [this, self, err, ok, callback = std::move(callback)]() mutable {
                        if (err) report_api_error(err);
                        guarded("callback", [&] { if (callback) callback(err, ok); });
                    });
                });
        }

        // ---------------------------------------------------------------- dispatching
        // Dispatches one update on the strand of the bot; done is called after the handler returns
        void async_dispatch(update upd, std::function<void()> done = {}) {
            auto self = shared_from_this();
            asio::post(strand_, [this, self, upd = std::move(upd), done = std::move(done)]() mutable {
                dispatch_on_strand(std::move(upd));
                if (done) done();
            });
        }

        // ---------------------------------------------------------------- long polling
        // Starts the getUpdates loop; calling it again while polling is a no-op. Errors retry with exponential
        // backoff unless the token is invalid/bot is missing (401/404, empty token, invalid base URL)
        void start_polling(polling_options options = {}) {
            auto self = shared_from_this();
            asio::dispatch(strand_, [this, self, options = std::move(options)]() mutable {
                if (polling_.load()) return;
                polling_.store(true);
                ++generation_;
                polling_options_ = std::move(options);
                if (polling_options_.retry_min.count() <= 0) polling_options_.retry_min = std::chrono::milliseconds(100);
                if (polling_options_.retry_max < polling_options_.retry_min)
                    polling_options_.retry_max = polling_options_.retry_min;
                retry_backoff_ms_ = polling_options_.retry_min;
                poll_step(generation_);
            });
        }

        // deleteWebhook (drop pending) -> getMe (for set_username) -> start_polling
        void start_polling_clean(polling_options options = {}, std::function<void(const error&)> callback = {}) {
            auto self = shared_from_this();
            api_->delete_webhook(true,
                [this, self, options = std::move(options), callback](const error& err, bool) mutable {
                    if (err) {
                        asio::post(strand_, [this, self, err, callback = std::move(callback)]() mutable {
                            report_api_error(err);
                            guarded("callback", [&] { if (callback) callback(err); });
                        });
                        return;
                    }
                    api_->get_me([this, self, options = std::move(options), callback = std::move(callback)](
                                     const error& me_err, const user& me) mutable {
                        asio::post(strand_,
                            [this, self, options = std::move(options), callback = std::move(callback), me_err, me]() mutable {
                                if (me_err) report_api_error(me_err);
                                else if (me.username) set_username(*me.username);
                                start_polling(options);
                                guarded("callback", [&] { if (callback) callback(me_err); });
                            });
                    });
                });
        }

        // Stops polling and cancels the in-flight getUpdates request. Called from a handler it takes effect at once.
        void stop_polling() {
            auto self = shared_from_this();
            asio::dispatch(strand_, [this, self] {
                polling_.store(false);
                ++generation_;
                if (retry_timer_) retry_timer_->cancel();
                if (poll_request_id_ != 0) {
                    api_->client()->cancel_request(poll_request_id_);
                    poll_request_id_ = 0;
                }
            });
        }

        [[nodiscard]] bool polling() const noexcept { return polling_.load(); }
        [[nodiscard]] std::int64_t offset() const noexcept { return offset_.load(); }
        void set_offset(const std::int64_t offset) { offset_.store(offset); }

        // ---------------------------------------------------------------- webhook
        // Adds "POST <path>" to the server: the update is parsed and dispatched, the answer is 200 {"ok":true}.
        // The optional secret token is checked against X-Telegram-Bot-Api-Secret-Token.
        void attach_webhook(http_server& server, std::string path = "/webhook", std::string secret_token = {}) {
            auto self = shared_from_this();
            server.add_route("POST", std::move(path),
                [self, secret_token = std::move(secret_token)](const http_request& request,
                    http_server::respond_cb respond) {
                    if (!secret_token.empty()) {
                        const auto header = request.header("x-telegram-bot-api-secret-token");
                        if (!header || header->size() != secret_token.size() ||
                            !detail::constant_time_equal(*header, secret_token)) {
                            respond(http_response::json(401, json::object{
                                {"ok", false}, {"error_code", 401}, {"description", "Invalid secret token"}}));
                            return;
                        }
                    }
                    try {
                        const json::value document = json::parse_value(request.body);
                        if (!document.is_object()) {
                            respond(http_response::json(400, json::object{
                                {"ok", false}, {"error_code", 400}, {"description", "Update must be an object"}}));
                            return;
                        }
                        self->async_dispatch(update::from_json(document));
                    } catch (const std::exception& exception) {
                        respond(http_response::json(400, json::object{
                            {"ok", false}, {"error_code", 400},
                            {"description", std::string("Invalid update: ") + exception.what()}}));
                        return;
                    }
                    respond(http_response::json(200, json::object{{"ok", true}}));
                });
        }

    private:
        struct command_entry {
            subscription_id id {0};
            command_handler handler;
        };

        enum class callback_match { exact, prefix, regex };

        struct callback_filter {
            subscription_id id {0};
            callback_match kind {callback_match::exact};
            std::string pattern;
            std::optional<std::regex> expression;
            callback_query_handler handler;
        };

        struct middleware_entry {
            subscription_id id {0};
            middleware handler;
        };

        // Private constructor; use bot::create(). The strand serializes all handler/middleware calls
        bot(asio::any_io_executor executor, std::shared_ptr<api> tg)
            : executor_(std::move(executor)), strand_(asio::make_strand(executor_)), api_(std::move(tg)) {}

        subscription_id next_id() noexcept { return ++next_subscription_id_; }

        static std::string normalize_command(std::string_view command) {
            if (!command.empty() && command.front() == '/') command.remove_prefix(1);
            const auto end = command.find('@');
            if (end != std::string_view::npos) command = command.substr(0, end);
            return detail::to_lower_ascii(std::string(command));
        }

        subscription_id replace_command(const std::string_view command, std::optional<std::string> description,
            command_handler handler) {
            const auto name = normalize_command(command);
            std::lock_guard lock(registry_mutex_);
            commands_.erase(name);
            const auto id = next_id();
            commands_[name].push_back(command_entry {id, std::move(handler)});
            if (description) command_descriptions_[name] = std::move(*description);
            else command_descriptions_.erase(name);
            return id;
        }

        subscription_id add_callback_filter(const callback_match kind, std::string pattern,
            std::optional<std::regex> expression, callback_query_handler handler) {
            std::lock_guard lock(registry_mutex_);
            const auto id = next_id();
            callback_filters_.push_back(std::make_shared<callback_filter>(
                callback_filter {id, kind, std::move(pattern), std::move(expression), std::move(handler)}));
            return id;
        }

        // Reports an API/polling error to on_polling_error without letting the handler escape
        void report_api_error(const error& err) noexcept {
            error_handler handler;
            {
                std::lock_guard lock(registry_mutex_);
                handler = on_polling_error_;
            }
            if (!handler) return;
            try {
                handler(err);
            } catch (...) {
            }
        }

        // Reports a handler exception to on_handler_error (the bot never terminates on a throwing handler)
        void report_handler_error(const std::string& message) noexcept {
            exception_handler handler;
            {
                std::lock_guard lock(registry_mutex_);
                handler = on_handler_error_;
            }
            if (!handler) return;
            try {
                handler(message);
            } catch (...) {
            }
        }

        // Runs a handler/middleware under try/catch and reports the exception with the handler name
        template <typename Function>
        void guarded(const char* name, Function&& function) noexcept {
            try {
                function();
            } catch (const std::exception& exception) {
                report_handler_error(std::string(name) + ": " + exception.what());
            } catch (...) {
                report_handler_error(std::string(name) + ": unknown exception");
            }
        }

        // Runs the middleware chain (built as a continuation chain) and then dispatch_handlers()
        void dispatch_on_strand(update upd) {
            const auto shared_upd = std::make_shared<update>(std::move(upd));
            auto chain = std::make_shared<std::vector<middleware>>();
            {
                std::lock_guard lock(registry_mutex_);
                chain->reserve(middlewares_.size());
                for (const auto& entry : middlewares_) chain->push_back(entry.handler);
            }
            auto index = std::make_shared<std::size_t>(0);
            auto next = std::make_shared<std::function<void()>>();
            *next = [this, shared_upd, chain, index, next]() {
                if (*index < chain->size()) {
                    const auto& item = (*chain)[(*index)++];
                    middleware_context context {
                        *shared_upd,
                        shared_upd->as_message(),
                        shared_upd->callback_query ? &*shared_upd->callback_query : nullptr,
                        shared_upd->inline_query ? &*shared_upd->inline_query : nullptr,
                        shared_upd->as_message() && shared_upd->as_message()->web_app_data
                            ? &*shared_upd->as_message()->web_app_data : nullptr,
                        *api_,
                    };
                    auto called = std::make_shared<bool>(false);
                    std::function<void()> once = [called, next] {
                        if (*called) return;
                        *called = true;
                        (*next)();
                    };
                    guarded("middleware", [&] { item(context, once); });
                    return;
                }
                dispatch_handlers(*shared_upd);
            };
            (*next)();
        }

        // Routes one update: on_update first, then callback filters / inline / chosen / checkout / web_app_data /
        // command / text / message fallback. on_web_app_data, commands and text handlers stop the fallthrough.
        // Handlers/filters/commands are copied under the registry lock first, so a handler may safely register or
        // remove handlers (and its own std::function) while an update is being dispatched.
        void dispatch_handlers(update& upd) {
            const message* msg = upd.as_message();
            std::optional<command> cmd;
            if (msg && msg->text) {
                auto parsed = parse_command(*msg->text);
                if (parsed.is_command()) cmd = std::move(parsed);
            }

            update_handler on_update;
            callback_query_handler on_callback_query;
            inline_query_handler on_inline_query;
            std::function<void(const chosen_inline_result&, api&)> on_chosen;
            std::function<void(const pre_checkout_query&, api&)> on_pre_checkout;
            web_app_data_handler on_web_app;
            message_handler on_text_handler;
            message_handler on_message_handler;
            std::vector<std::shared_ptr<callback_filter>> filters;
            std::vector<command_handler> command_handlers;
            std::string username;
            {
                std::lock_guard lock(registry_mutex_);
                username = username_;
                on_update = on_update_;
                if (upd.callback_query) {
                    on_callback_query = on_callback_query_;
                    filters = callback_filters_;
                } else if (upd.inline_query) {
                    on_inline_query = on_inline_query_;
                } else if (upd.chosen_inline_result) {
                    on_chosen = on_chosen_inline_result_;
                } else if (upd.pre_checkout_query) {
                    on_pre_checkout = on_pre_checkout_query_;
                } else if (msg) {
                    if (msg->web_app_data) on_web_app = on_web_app_data_;
                    if (msg->text) on_text_handler = on_text_;
                    on_message_handler = on_message_;
                    if (cmd) {
                        if (const auto it = commands_.find(cmd->name); it != commands_.end())
                            for (const auto& entry : it->second) command_handlers.push_back(entry.handler);
                    }
                }
            }

            if (on_update) guarded("on_update", [&] { on_update(upd, *api_); });

            if (upd.callback_query) {
                const callback_context context {upd, *upd.callback_query, api_};
                bool matched = false;
                const std::string& data = upd.callback_query->data.has_value()
                    ? *upd.callback_query->data : empty_string();
                for (const auto& filter_ptr : filters) {
                    if (!filter_ptr || !filter_ptr->handler) continue;
                    const auto& filter = *filter_ptr;
                    bool match = false;
                    if (filter.kind == callback_match::exact) match = data == filter.pattern;
                    else if (filter.kind == callback_match::prefix) match = data.starts_with(filter.pattern);
                    else if (filter.expression) match = std::regex_match(data, *filter.expression);
                    if (!match) continue;
                    matched = true;
                    guarded("on_callback", [&] { filter.handler(context); });
                }
                if (!matched && on_callback_query) {
                    guarded("on_callback_query", [&] { on_callback_query(context); });
                }
                return;
            }
            if (upd.inline_query) {
                if (on_inline_query) {
                    inline_context context {upd, *upd.inline_query, api_};
                    guarded("on_inline_query", [&] { on_inline_query(context); });
                }
                return;
            }
            if (upd.chosen_inline_result) {
                if (on_chosen) {
                    guarded("on_chosen_inline_result", [&] { on_chosen(*upd.chosen_inline_result, *api_); });
                }
                return;
            }
            if (upd.pre_checkout_query) {
                if (on_pre_checkout) {
                    guarded("on_pre_checkout_query", [&] { on_pre_checkout(*upd.pre_checkout_query, *api_); });
                }
                return;
            }
            if (!msg) return;

            if (msg->web_app_data && on_web_app) {
                web_app_context context {upd, *msg, *msg->web_app_data, api_};
                guarded("on_web_app_data", [&] { on_web_app(context); });
                return;
            }

            if (cmd) {
                const bool for_other_bot = !cmd->mention.empty() && !username.empty() &&
                    detail::to_lower_ascii(cmd->mention) != username;
                if (for_other_bot) {
                    // Explicitly addressed to another bot in a group: ignore it instead of showing it to on_text
                    return;
                }
                if (!command_handlers.empty()) {
                    message_context context {upd, *msg, api_};
                    for (const auto& handler : command_handlers)
                        guarded("on_command", [&] { handler(context, cmd->args); });
                    return;
                }
            }
            if (msg->text) {
                if (on_text_handler) {
                    message_context context {upd, *msg, api_};
                    guarded("on_text", [&] { on_text_handler(context); });
                    return;
                }
            }
            if (on_message_handler) {
                message_context context {upd, *msg, api_};
                guarded("on_message", [&] { on_message_handler(context); });
            }
        }

        static const std::string& empty_string() {
            static const std::string value;
            return value;
        }

        // One getUpdates call; generation is bumped by stop_polling()/start_polling() to ignore stale answers
        void poll_step(const std::uint64_t generation) {
            if (!polling_.load() || generation != generation_) return;
            get_updates_options options = polling_options_.updates;
            options.offset = offset_.load();
            poll_request_id_ = api_->get_updates(std::move(options),
                [this, self = shared_from_this(), generation](const error& err, const std::vector<update>& updates) {
                    asio::post(strand_, [this, self, generation, err, updates] {
                        if (generation == generation_) poll_request_id_ = 0;
                        on_poll_result(generation, err, updates);
                    });
                });
        }

        // Schedules the next poll after an error with doubling delay up to retry_max
        void schedule_retry(const std::uint64_t generation) {
            if (!polling_.load() || generation != generation_) return;
            if (!retry_timer_) retry_timer_ = std::make_shared<asio::steady_timer>(strand_);
            const auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(retry_backoff_ms_);
            retry_timer_->expires_after(delay);
            retry_backoff_ms_ = std::min(retry_backoff_ms_ * 2, polling_options_.retry_max);
            retry_timer_->async_wait([this, self = shared_from_this(), generation](const error_code& ec) {
                if (ec) return;
                poll_step(generation);
            });
        }

        // Handles the getUpdates answer: stops on fatal errors, otherwise dispatches the updates and advances the offset
        void on_poll_result(const std::uint64_t generation, const error& err, const std::vector<update>& updates) {
            if (!polling_.load() || generation != generation_) return;
            if (err) {
                report_api_error(err);
                // An invalid token, a removed bot or a broken configuration will never start working: stop
                if ((err.code == errc::api_error && (err.api_code == 401 || err.api_code == 404)) ||
                    err.code == errc::empty_token || err.code == errc::invalid_base_url) {
                    stop_polling();
                    return;
                }
                schedule_retry(generation);
                return;
            }
            retry_backoff_ms_ = polling_options_.retry_min;
            for (const auto& upd : updates) {
                const auto next = upd.update_id + 1;
                if (next > offset_.load()) offset_.store(next);
                dispatch_on_strand(upd);
                if (!polling_.load() || generation != generation_) return;
            }
            poll_step(generation);
        }

        asio::any_io_executor executor_;
        asio::strand<asio::any_io_executor> strand_;
        std::shared_ptr<api> api_;
        std::string username_;
        mutable std::recursive_mutex registry_mutex_;

        subscription_id next_subscription_id_ {0};
        std::map<std::string, std::vector<command_entry>> commands_;
        std::map<std::string, std::string> command_descriptions_;
        std::vector<std::shared_ptr<callback_filter>> callback_filters_;
        std::vector<middleware_entry> middlewares_;

        subscription_id on_text_id_ {0}, on_message_id_ {0}, on_web_app_id_ {0}, on_callback_query_id_ {0};
        subscription_id on_inline_query_id_ {0}, on_chosen_inline_result_id_ {0}, on_pre_checkout_query_id_ {0};
        subscription_id on_update_id_ {0}, on_polling_error_id_ {0}, on_handler_error_id_ {0};

        message_handler on_text_;
        message_handler on_message_;
        web_app_data_handler on_web_app_data_;
        callback_query_handler on_callback_query_;
        inline_query_handler on_inline_query_;
        std::function<void(const chosen_inline_result&, api&)> on_chosen_inline_result_;
        std::function<void(const pre_checkout_query&, api&)> on_pre_checkout_query_;
        update_handler on_update_;
        error_handler on_polling_error_;
        exception_handler on_handler_error_;

        std::atomic<bool> polling_ {false};
        std::atomic<std::int64_t> offset_ {0};
        std::uint64_t generation_ {0};
        polling_options polling_options_;
        std::chrono::milliseconds retry_backoff_ms_ {1000};
        std::shared_ptr<asio::steady_timer> retry_timer_;
        http_client::request_id poll_request_id_ {0};
    };

    // Runs io until it has no work or a signal arrives (the signal stops polling). Call start_polling()/serve first.
    inline void run_bot(asio::io_context& io, const std::shared_ptr<bot>& my_bot,
        const std::initializer_list<int> signals = {SIGINT, SIGTERM}, const std::size_t threads = 1) {
        auto signal_set = std::make_shared<asio::signal_set>(io);
        if (signals.size() != 0) {
            for (const int signal : signals) signal_set->add(signal);
            signal_set->async_wait([my_bot, &io, signal_set](const error_code& ec, int) {
                if (!ec && my_bot) {
                    my_bot->stop_polling();
                    // Let the stop_polling handler run on the bot strand before stopping the io_context
                    asio::post(my_bot->get_executor(), [&io] { io.stop(); });
                } else {
                    io.stop();
                }
            });
        }
        std::vector<std::thread> workers;
        for (std::size_t i = 1; i < std::max<std::size_t>(threads, 1); ++i)
            workers.emplace_back([&io] { io.run(); });
        io.run();
        for (auto& worker : workers) worker.join();
    }

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_BOT_HPP
