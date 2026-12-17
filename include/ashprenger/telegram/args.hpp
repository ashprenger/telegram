// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Named argument structures for the Bot API methods (C++20 designated initializers) and parse_mode.

#ifndef ASHPRENGER_TELEGRAM_ARGS_HPP
#define ASHPRENGER_TELEGRAM_ARGS_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "files.hpp"
#include "keyboard.hpp"
#include "types.hpp"

namespace ashprenger::telegram {

    // Text formatting mode of the Bot API (HTML, Markdown, MarkdownV2) or "none" to send plain text
    enum class parse_mode { none, html, markdown, markdown_v2 };

    // the string sent to the Bot API; empty for parse_mode::none
    inline const char* parse_mode_name(const parse_mode mode) {
        switch (mode) {
            case parse_mode::html: return "HTML";
            case parse_mode::markdown: return "Markdown";
            case parse_mode::markdown_v2: return "MarkdownV2";
            case parse_mode::none: break;
        }
        return "";
    }

    // Numeric chat id or @username / channel name
    using chat_ref = std::variant<std::int64_t, std::string>;

    // Converts a chat_ref to the JSON value of the chat_id parameter (number or string)
    inline json::value chat_ref_value(const chat_ref& ref) {
        if (const auto* id = std::get_if<std::int64_t>(&ref)) return json::value(*id);
        return json::value(std::get<std::string>(ref));
    }

    // Explicit constructors for chat_ref: chat_id(42) or chat_id("@channel")
    inline chat_ref chat_id(const std::int64_t id) { return chat_ref {id}; }
    inline chat_ref chat_id(const std::string_view username) { return chat_ref {std::string(username)}; }

    // Named arguments of api::send_message(const send_message_args&) — use C++20 designated initializers:
    // send_message({.chat_id = 42, .text = "hi", .parse_mode = "HTML"});
    struct send_message_args {
        chat_ref chat_id {};
        std::string text;
        std::string parse_mode;
        std::optional<std::int64_t> reply_to_message_id;
        std::optional<std::int64_t> message_thread_id;
        std::optional<json::value> reply_markup;
        bool disable_notification {false};
        bool protect_content {false};
        bool disable_web_page_preview {false};
        bool allow_sending_without_reply {false};
        json::object extra;
    };

    // Named arguments of api::edit_message_text(const edit_message_text_args&)
    struct edit_message_text_args {
        chat_ref chat_id {};
        std::int64_t message_id {0};
        std::string text;
        std::string parse_mode;
        std::optional<json::value> reply_markup;
        bool disable_web_page_preview {false};
        json::object extra;
    };

    // Named arguments of api::delete_message(const delete_message_args&)
    struct delete_message_args {
        chat_ref chat_id {};
        std::int64_t message_id {0};
    };

    // Named arguments of api::send_chat_action(const send_chat_action_args&); action is "typing", "upload_photo", ...
    struct send_chat_action_args {
        chat_ref chat_id {};
        std::string action {"typing"};
    };

    // Named arguments of api::send_photo(const send_photo_args&): media is a file_id/URL or a file_source
    struct send_photo_args {
        chat_ref chat_id {};
        std::variant<std::string, file_source> media {};
        std::string caption;
        std::string parse_mode;
        std::optional<std::int64_t> reply_to_message_id;
        std::optional<std::int64_t> message_thread_id;
        std::optional<json::value> reply_markup;
        bool disable_notification {false};
        bool protect_content {false};
        json::object extra;
    };

    // Named arguments of api::send_document(const send_document_args&): media is a file_id/URL or a file_source
    struct send_document_args {
        chat_ref chat_id {};
        std::variant<std::string, file_source> media {};
        std::string caption;
        std::string parse_mode;
        std::optional<std::int64_t> reply_to_message_id;
        std::optional<std::int64_t> message_thread_id;
        std::optional<json::value> reply_markup;
        bool disable_notification {false};
        bool protect_content {false};
        json::object extra;
    };

    // Named arguments of api::answer_callback_query(const answer_callback_query_args&)
    struct answer_callback_query_args {
        std::string callback_query_id;
        std::string text;
        bool show_alert {false};
        std::string url;
        int cache_time {0};
    };

    // Named arguments of api::answer_inline_query(const answer_inline_query_args&)
    struct answer_inline_query_args {
        std::string inline_query_id;
        json::array results;
        int cache_time {300};
        bool is_personal {false};
        std::string next_offset;
    };

    // Named arguments of api::set_webhook(const set_webhook_args&)
    struct set_webhook_args {
        std::string url;
        std::string secret_token;
        std::vector<std::string> allowed_updates;
        bool drop_pending_updates {false};
        json::object extra;
    };

    // Named arguments of api::set_chat_menu_button(const set_chat_menu_button_args&)
    struct set_chat_menu_button_args {
        std::optional<std::int64_t> chat_id;
        json::object menu_button;
    };

    // Named arguments of api::copy_message(const copy_message_args&)
    struct copy_message_args {
        chat_ref chat_id {};
        chat_ref from_chat_id {};
        std::int64_t message_id {0};
        std::string caption;
        std::string parse_mode;
        std::optional<std::int64_t> reply_to_message_id;
        std::optional<json::value> reply_markup;
        bool disable_notification {false};
        bool protect_content {false};
        json::object extra;
    };

    // One element of a media group for sendMediaGroup
    struct input_media {
        std::string type {"photo"};    // photo, video, document, audio
        std::string media;             // file_id / URL (use send_media_group_upload for local files)
        std::string caption;
        std::string parse_mode;
        bool has_spoiler {false};

        static input_media photo(std::string media, std::string caption = {}, std::string parse_mode = {}) {
            input_media item;
            item.type = "photo";
            item.media = std::move(media);
            item.caption = std::move(caption);
            item.parse_mode = std::move(parse_mode);
            return item;
        }

        static input_media video(std::string media, std::string caption = {}, std::string parse_mode = {}) {
            input_media item;
            item.type = "video";
            item.media = std::move(media);
            item.caption = std::move(caption);
            item.parse_mode = std::move(parse_mode);
            return item;
        }

        static input_media document(std::string media, std::string caption = {}, std::string parse_mode = {}) {
            input_media item;
            item.type = "document";
            item.media = std::move(media);
            item.caption = std::move(caption);
            item.parse_mode = std::move(parse_mode);
            return item;
        }

        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("type", type).set("media", media);
            if (!caption.empty()) object.set("caption", caption);
            if (!parse_mode.empty()) object.set("parse_mode", parse_mode);
            if (has_spoiler) object.set("has_spoiler", true);
            return object;
        }
    };

    // Named arguments of api::send_media_group(const send_media_group_args&) (existing file_id/URL media only)
    struct send_media_group_args {
        chat_ref chat_id {};
        std::vector<input_media> media;
        std::optional<std::int64_t> reply_to_message_id;
        std::optional<std::int64_t> message_thread_id;
        bool disable_notification {false};
        bool protect_content {false};
        json::object extra;
    };

    // Named arguments of api::set_my_commands(const set_my_commands_args&)
    struct set_my_commands_args {
        std::vector<bot_command> commands;
        std::string language_code;
        std::optional<json::object> scope;
    };

    // Named arguments of api::ban_chat_member(const ban_chat_member_args&)
    struct ban_chat_member_args {
        chat_ref chat_id {};
        std::int64_t user_id {0};
        std::optional<std::int64_t> until_date;
        bool revoke_messages {false};
    };

    // Named arguments of api::get_chat_member(const get_chat_member_args&)
    struct get_chat_member_args {
        chat_ref chat_id {};
        std::int64_t user_id {0};
    };

    // Link preview options of a message (Bot API LinkPreviewOptions)
    struct link_preview_options {
        bool is_disabled {false};
        std::optional<std::string> url;
        bool prefer_small_media {false};
        bool prefer_large_media {false};
        bool show_above_text {false};

        [[nodiscard]] json::object to_json() const {
            json::object object;
            if (is_disabled) object.set("is_disabled", true);
            if (url) object.set("url", *url);
            if (prefer_small_media) object.set("prefer_small_media", true);
            if (prefer_large_media) object.set("prefer_large_media", true);
            if (show_above_text) object.set("show_above_text", true);
            return object;
        }
    };

    // Reply parameters for reply_parameters (Bot API ReplyParameters), including a quoted part of the message
    struct reply_parameters {
        std::int64_t message_id {0};
        bool allow_sending_without_reply {false};
        std::optional<std::string> quote;
        std::optional<std::string> quote_parse_mode;

        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("message_id", message_id);
            if (allow_sending_without_reply) object.set("allow_sending_without_reply", true);
            if (quote) object.set("quote", *quote);
            if (quote_parse_mode) object.set("quote_parse_mode", *quote_parse_mode);
            return object;
        }
    };

    // One media item of sendMediaGroup for send_media_group_upload(): either an existing file_id/URL or a local file
    struct upload_media {
        std::string type {"photo"};    // photo, video, document, audio
        std::variant<std::string, file_source> media {};
        std::string caption;
        std::string parse_mode;
        bool has_spoiler {false};

        static upload_media photo(std::variant<std::string, file_source> media, std::string caption = {},
            std::string parse_mode = {}) {
            upload_media item;
            item.type = "photo";
            item.media = std::move(media);
            item.caption = std::move(caption);
            item.parse_mode = std::move(parse_mode);
            return item;
        }

        static upload_media video(std::variant<std::string, file_source> media, std::string caption = {},
            std::string parse_mode = {}) {
            upload_media item;
            item.type = "video";
            item.media = std::move(media);
            item.caption = std::move(caption);
            item.parse_mode = std::move(parse_mode);
            return item;
        }

        static upload_media document(std::variant<std::string, file_source> media, std::string caption = {},
            std::string parse_mode = {}) {
            upload_media item;
            item.type = "document";
            item.media = std::move(media);
            item.caption = std::move(caption);
            item.parse_mode = std::move(parse_mode);
            return item;
        }
    };

    // Named arguments of api::get_chat(const get_chat_args&)
    struct get_chat_args {
        chat_ref chat_id {};
    };

    // Named arguments of api::pin_chat_message(const pin_chat_message_args&)
    struct pin_chat_message_args {
        chat_ref chat_id {};
        std::int64_t message_id {0};
        bool disable_notification {false};
    };

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_ARGS_HPP
