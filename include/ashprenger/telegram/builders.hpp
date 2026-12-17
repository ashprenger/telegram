// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Fluent builders for keyboards, inline query results and small validation helpers.

#ifndef ASHPRENGER_TELEGRAM_BUILDERS_HPP
#define ASHPRENGER_TELEGRAM_BUILDERS_HPP

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "args.hpp"
#include <ashprenger/json.hpp>
#include "keyboard.hpp"

namespace ashprenger::telegram::builders {

    // Telegram limits callback_data to 1..64 bytes; empty data makes the button unusable
    inline bool valid_callback_data(const std::string_view data) {
        return !data.empty() && data.size() <= 64;
    }

    // Same as valid_callback_data(), but throws std::invalid_argument for the builder functions
    inline std::string_view validate_callback_data(const std::string_view data) {
        if (data.empty()) throw std::invalid_argument("callback_data must not be empty");
        if (data.size() > 64) throw std::invalid_argument("callback_data must be at most 64 bytes");
        return data;
    }

    // ---------------------------------------------------------------- inline keyboard
    // Inline keyboard button -> callback_query with the given data (validated, 1..64 bytes)
    inline inline_keyboard_button callback_button(const std::string_view text, const std::string_view data) {
        validate_callback_data(data);
        return inline_keyboard_button::callback(text, data);
    }

    // Inline keyboard button that opens a URL
    inline inline_keyboard_button url_button(const std::string_view text, const std::string_view url) {
        return inline_keyboard_button::link(text, url);
    }

    // Inline keyboard button that opens a Telegram Mini App
    inline inline_keyboard_button web_app_button(const std::string_view text, const std::string_view url) {
        return inline_keyboard_button::mini_app(text, url);
    }

    // Empty inline keyboard, ready for add_row()/add_button()
    inline inline_keyboard_markup inline_keyboard() { return {}; }

    // Inline keyboard from an initializer list of button rows: inline_keyboard({{callback_button(...), ...}})
    inline inline_keyboard_markup inline_keyboard(
        const std::initializer_list<std::vector<inline_keyboard_button>> rows) {
        inline_keyboard_markup markup;
        for (const auto& row : rows) markup.add_row(row);
        return markup;
    }

    // ---------------------------------------------------------------- reply keyboard
    // Reply keyboard buttons: plain text, contact/location request, Mini App (web_app)
    inline keyboard_button text_button(const std::string_view text) {
        return keyboard_button::text_button(text);
    }

    inline keyboard_button contact_button(const std::string_view text) {
        return keyboard_button::contact(text);
    }

    inline keyboard_button location_button(const std::string_view text) {
        return keyboard_button::location(text);
    }

    inline keyboard_button reply_web_app_button(const std::string_view text, const std::string_view url) {
        return keyboard_button::mini_app(text, url);
    }

    // Empty reply keyboard, ready for add_row()
    inline reply_keyboard_markup reply_keyboard() { return {}; }

    // Reply keyboard from an initializer list of button rows: reply_keyboard({{text_button("A")}})
    inline reply_keyboard_markup reply_keyboard(
        const std::initializer_list<std::vector<keyboard_button>> rows) {
        reply_keyboard_markup keyboard;
        for (const auto& row : rows) keyboard.add_row(row);
        return keyboard;
    }

    // ---------------------------------------------------------------- inline query results
    // Compact builders of InlineQueryResult objects for answer_inline_query()
    namespace inline_result {

        // An article result whose message_text is sent to the chat when the user picks it
        inline json::object article(std::string id, std::string title, std::string message_text,
            std::string description = {}, const parse_mode mode = parse_mode::none,
            std::optional<json::value> reply_markup = {}) {
            json::object content;
            content.set("message_text", std::move(message_text));
            if (const std::string_view mode_name = parse_mode_name(mode); !mode_name.empty())
                content.set("parse_mode", std::string(mode_name));
            json::object result;
            result.set("type", "article").set("id", std::move(id)).set("title", std::move(title));
            if (!description.empty()) result.set("description", std::move(description));
            result.set("input_message_content", std::move(content));
            if (reply_markup) result.set("reply_markup", *reply_markup);
            return result;
        }

        // A photo result by URL or file_id (thumbnail is shown in the list of inline results; when not given it
        // defaults to photo_url, because Bot API requires thumbnail_url in InlineQueryResultPhoto)
        inline json::object photo(std::string id, std::string photo_url_or_file_id, std::string thumbnail_url = {},
            std::string title = {}, std::string description = {}) {
            json::object result;
            result.set("type", "photo").set("id", std::move(id));
            if (thumbnail_url.empty()) thumbnail_url = photo_url_or_file_id;
            result.set("photo_url", std::move(photo_url_or_file_id));
            result.set("thumbnail_url", std::move(thumbnail_url));
            if (!title.empty()) result.set("title", std::move(title));
            if (!description.empty()) result.set("description", std::move(description));
            return result;
        }

        // A document result by URL with the required MIME type
        inline json::object document(std::string id, std::string document_url, std::string mime_type,
            std::string title = {}, std::string description = {}) {
            json::object result;
            result.set("type", "document").set("id", std::move(id));
            result.set("document_url", std::move(document_url));
            result.set("mime_type", std::move(mime_type));
            if (!title.empty()) result.set("title", std::move(title));
            if (!description.empty()) result.set("description", std::move(description));
            return result;
        }

    } // namespace inline_result

} // namespace ashprenger::telegram::builders

#endif //ASHPRENGER_TELEGRAM_BUILDERS_HPP
