// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Reply and inline keyboards of the Bot API, including WebApp buttons of Telegram Mini Apps, and menu buttons.

#ifndef ASHPRENGER_TELEGRAM_KEYBOARD_HPP
#define ASHPRENGER_TELEGRAM_KEYBOARD_HPP

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <ashprenger/json.hpp>

namespace ashprenger::telegram {

    // WebAppInfo: the HTTPS URL of a Telegram Mini App that a button opens
    struct web_app_info {
        std::string url;

        [[nodiscard]] json::object to_json() const { return json::object{{"url", url}}; }
    };

    // One button of an inline keyboard (attached to a message)
    struct inline_keyboard_button {
        std::string text;
        std::optional<std::string> url;
        std::optional<std::string> callback_data;
        std::optional<std::string> switch_inline_query;
        std::optional<std::string> switch_inline_query_current_chat;
        std::optional<std::string> switch_inline_query_chosen_chat;
        std::optional<std::string> copy_text;
        std::optional<web_app_info> web_app;
        std::optional<std::string> login_url;
        std::optional<bool> pay;

        static inline_keyboard_button callback(const std::string_view text, const std::string_view data) {
            inline_keyboard_button button;
            button.text = std::string(text);
            button.callback_data = std::string(data);
            return button;
        }

        static inline_keyboard_button link(const std::string_view text, const std::string_view target) {
            inline_keyboard_button button;
            button.text = std::string(text);
            button.url = std::string(target);
            return button;
        }

        // A Mini App button: Telegram calls the bot with a web_app_data message when the user shares data, or
        // the Mini App talks to the bot through the Bot API directly (answerWebAppQuery)
        static inline_keyboard_button mini_app(const std::string_view text, const std::string_view url) {
            inline_keyboard_button button;
            button.text = std::string(text);
            button.web_app = web_app_info{std::string(url)};
            return button;
        }

        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("text", text);
            if (url) object.set("url", *url);
            if (callback_data) object.set("callback_data", *callback_data);
            if (switch_inline_query) object.set("switch_inline_query", *switch_inline_query);
            if (switch_inline_query_current_chat)
                object.set("switch_inline_query_current_chat", *switch_inline_query_current_chat);
            if (switch_inline_query_chosen_chat)
                object.set("switch_inline_query_chosen_chat", *switch_inline_query_chosen_chat);
            if (copy_text) object.set("copy_text", json::object{{"text", *copy_text}});
            if (web_app) object.set("web_app", web_app->to_json());
            if (login_url) object.set("login_url", json::object{{"url", *login_url}});
            if (pay) object.set("pay", *pay);
            return object;
        }
    };

    // A grid of inline buttons attached to a message (reply_markup.inline_keyboard)
    struct inline_keyboard_markup {
        std::vector<std::vector<inline_keyboard_button>> rows;

        // Appends a row of buttons; rows are shown one under another
        inline_keyboard_markup& add_row(std::vector<inline_keyboard_button> row) {
            rows.push_back(std::move(row));
            return *this;
        }

        // Appends a button to the last row (creates the row when the keyboard is empty)
        inline_keyboard_markup& add_button(inline_keyboard_button button) {
            if (rows.empty()) rows.emplace_back();
            rows.back().push_back(std::move(button));
            return *this;
        }

        // Serializes the keyboard to the reply_markup JSON object of the Bot API
        [[nodiscard]] json::object to_json() const {
            json::array keyboard;
            for (const auto& row : rows) {
                json::array buttons;
                for (const auto& button : row) buttons.push_back(button.to_json());
                keyboard.push_back(std::move(buttons));
            }
            return json::object{{"inline_keyboard", std::move(keyboard)}};
        }
    };

    // One button of a reply keyboard (replaces the keyboard of the chat)
    struct keyboard_button {
        std::string text;
        std::optional<web_app_info> web_app;
        bool request_contact {false};
        bool request_location {false};
        bool request_poll {false};

        // A plain text button: Telegram sends the text as a regular message
        static keyboard_button text_button(const std::string_view text) {
            keyboard_button button;
            button.text = std::string(text);
            return button;
        }

        // Pressing this button opens a Mini App and sends its result back as a message.web_app_data update
        static keyboard_button mini_app(const std::string_view text, const std::string_view url) {
            keyboard_button button;
            button.text = std::string(text);
            button.web_app = web_app_info{std::string(url)};
            return button;
        }

        // Asks the user to share a phone number (requires a private chat and a reply keyboard)
        static keyboard_button contact(const std::string_view text) {
            keyboard_button button;
            button.text = std::string(text);
            button.request_contact = true;
            return button;
        }

        // Asks the user to share a location
        static keyboard_button location(const std::string_view text) {
            keyboard_button button;
            button.text = std::string(text);
            button.request_location = true;
            return button;
        }

        // Serializes the button of a reply keyboard
        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("text", text);
            if (web_app) object.set("web_app", web_app->to_json());
            if (request_contact) object.set("request_contact", true);
            if (request_location) object.set("request_location", true);
            if (request_poll) object.set("request_poll", json::object{});
            return object;
        }
    };

    // A custom keyboard that replaces the system keyboard of the chat (reply_markup.keyboard)
    struct reply_keyboard_markup {
        std::vector<std::vector<keyboard_button>> rows;
        bool resize_keyboard {true};
        bool one_time_keyboard {false};
        bool is_persistent {false};
        bool selective {false};
        std::optional<std::string> input_field_placeholder;

        // Appends a row of buttons
        reply_keyboard_markup& add_row(std::vector<keyboard_button> row) {
            rows.push_back(std::move(row));
            return *this;
        }

        // Serializes the keyboard to the reply_markup JSON object of the Bot API
        [[nodiscard]] json::object to_json() const {
            json::array keyboard;
            for (const auto& row : rows) {
                json::array buttons;
                for (const auto& button : row) buttons.push_back(button.to_json());
                keyboard.push_back(std::move(buttons));
            }
            json::object object;
            object.set("keyboard", std::move(keyboard));
            if (resize_keyboard) object.set("resize_keyboard", true);
            if (one_time_keyboard) object.set("one_time_keyboard", true);
            if (is_persistent) object.set("is_persistent", true);
            if (selective) object.set("selective", true);
            if (input_field_placeholder) object.set("input_field_placeholder", *input_field_placeholder);
            return object;
        }
    };

    // Removes the reply keyboard from the chat
    struct reply_keyboard_remove {
        bool remove_keyboard {true};
        bool selective {false};

        [[nodiscard]] json::object to_json() const {
            json::object object{{"remove_keyboard", remove_keyboard}};
            if (selective) object.set("selective", true);
            return object;
        }
    };

    // Forces the user to reply to the message (reply_markup.force_reply)
    struct force_reply {
        std::optional<std::string> input_field_placeholder;
        bool selective {false};

        [[nodiscard]] json::object to_json() const {
            json::object object{{"force_reply", true}};
            if (input_field_placeholder) object.set("input_field_placeholder", *input_field_placeholder);
            if (selective) object.set("selective", true);
            return object;
        }
    };

    // ---------------------------------------------------------------- menu button of a chat / the bot
    // The default menu button that shows the list of bot commands (menu_button.type == "commands")
    struct menu_button_commands {
        bool is_default {false};

        [[nodiscard]] json::object to_json() const {
            return json::object{{"type", "commands"}};
        }
    };

    // The menu button that opens a Telegram Mini App (menu_button.type == "web_app")
    struct menu_button_web_app {
        std::string text = "Open";
        web_app_info web_app;

        [[nodiscard]] json::object to_json() const {
            return json::object{{"type", "web_app"}, {"text", text}, {"web_app", web_app.to_json()}};
        }
    };

    // Resets the menu button to the default behaviour of Telegram
    struct menu_button_default {
        [[nodiscard]] json::object to_json() const { return json::object{{"type", "default"}}; }
    };

    // A shortcut to attach any reply markup object to a parameter list
    inline json::value markup_json(const inline_keyboard_markup& markup) { return markup.to_json(); }
    inline json::value markup_json(const reply_keyboard_markup& markup) { return markup.to_json(); }
    inline json::value markup_json(const reply_keyboard_remove& markup) { return markup.to_json(); }
    inline json::value markup_json(const force_reply& markup) { return markup.to_json(); }

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_KEYBOARD_HPP
