// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Telegram Bot API data model: users, chats, messages, callback/inline queries, Mini App data and updates.
//
// The structures are plain C++ values parsed from the JSON of the Bot API. Optional fields of Telegram are
// std::optional, unknown extra members of an update are kept in update::raw.

#ifndef ASHPRENGER_TELEGRAM_TYPES_HPP
#define ASHPRENGER_TELEGRAM_TYPES_HPP

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <ashprenger/json.hpp>

namespace ashprenger::telegram {

    // ---------------------------------------------------------------- JSON helpers
    namespace detail {
        inline const json::value* member(const json::value& value, const std::string_view key) {
            if (!value.is_object()) return nullptr;
            return value.find(key);
        }

        inline std::optional<std::string> string_member(const json::value& value, const std::string_view key) {
            const auto* item = member(value, key);
            if (!item || !item->is_string()) return std::nullopt;
            return std::string(item->as_string());
        }

        inline std::string string_or(const json::value& value, const std::string_view key, std::string fallback = {}) {
            auto item = string_member(value, key);
            return item ? std::move(*item) : std::move(fallback);
        }

        inline bool is_numeric(const json::value& value) {
            return value.is_number() || value.is_u_number() || value.is_floating();
        }

        inline std::optional<std::int64_t> int_member(const json::value& value, const std::string_view key) {
            const auto* item = member(value, key);
            if (!item || !is_numeric(*item)) return std::nullopt;
            return item->try_as<std::int64_t>();
        }

        inline std::int64_t int_or(const json::value& value, const std::string_view key, const std::int64_t fallback = 0) {
            auto item = int_member(value, key);
            return item ? *item : fallback;
        }

        inline std::optional<bool> bool_member(const json::value& value, const std::string_view key) {
            const auto* item = member(value, key);
            if (!item || !item->is_boolean()) return std::nullopt;
            return item->as_bool();
        }

        inline bool bool_or(const json::value& value, const std::string_view key, const bool fallback = false) {
            auto item = bool_member(value, key);
            return item ? *item : fallback;
        }

        inline std::optional<json::object> object_member(const json::value& value, const std::string_view key) {
            const auto* item = member(value, key);
            if (!item || !item->is_object()) return std::nullopt;
            return item->as_object();
        }

        inline std::optional<json::array> array_member(const json::value& value, const std::string_view key) {
            const auto* item = member(value, key);
            if (!item || !item->is_array()) return std::nullopt;
            return item->as_array();
        }
    } // namespace detail

    // ---------------------------------------------------------------- data model
    // The type of a chat; unknown does not parse and keeps the original string in chat::type_name
    enum class chat_type { private_chat, group, supergroup, channel, unknown };

    inline chat_type parse_chat_type(const std::string_view text) {
        if (text == "private") return chat_type::private_chat;
        if (text == "group") return chat_type::group;
        if (text == "supergroup") return chat_type::supergroup;
        if (text == "channel") return chat_type::channel;
        return chat_type::unknown;
    }

    inline std::string_view chat_type_name(const chat_type type) {
        switch (type) {
            case chat_type::private_chat: return "private";
            case chat_type::group: return "group";
            case chat_type::supergroup: return "supergroup";
            case chat_type::channel: return "channel";
            case chat_type::unknown: return "unknown";
        }
        return "unknown";
    }

    // A Telegram account or bot (Bot API User)
    struct user {
        std::int64_t id {0};
        bool is_bot {false};
        std::string first_name;
        std::optional<std::string> last_name;
        std::optional<std::string> username;
        std::optional<std::string> language_code;
        bool is_premium {false};
        std::optional<bool> added_to_attachment_menu;
        bool can_join_groups {false};
        bool can_read_all_group_messages {false};
        bool supports_inline_queries {false};
        bool can_connect_to_business {false};

        // "First (@username)" for logs and greeting messages
        [[nodiscard]] std::string display_name() const {
            if (!username) return first_name;
            return first_name + " (@" + *username + ")";
        }

        // Parses a Bot API User object; missing fields keep their defaults
        static user from_json(const json::value& value) {
            user result;
            result.id = detail::int_or(value, "id");
            result.is_bot = detail::bool_or(value, "is_bot");
            result.first_name = detail::string_or(value, "first_name");
            result.last_name = detail::string_member(value, "last_name");
            result.username = detail::string_member(value, "username");
            result.language_code = detail::string_member(value, "language_code");
            result.is_premium = detail::bool_or(value, "is_premium");
            result.added_to_attachment_menu = detail::bool_member(value, "added_to_attachment_menu");
            result.can_join_groups = detail::bool_or(value, "can_join_groups");
            result.can_read_all_group_messages = detail::bool_or(value, "can_read_all_group_messages");
            result.supports_inline_queries = detail::bool_or(value, "supports_inline_queries");
            result.can_connect_to_business = detail::bool_or(value, "can_connect_to_business");
            return result;
        }

        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("id", id).set("is_bot", is_bot).set("first_name", first_name);
            if (last_name) object.set("last_name", *last_name);
            if (username) object.set("username", *username);
            if (language_code) object.set("language_code", *language_code);
            if (is_premium) object.set("is_premium", true);
            if (added_to_attachment_menu) object.set("added_to_attachment_menu", *added_to_attachment_menu);
            if (can_join_groups) object.set("can_join_groups", true);
            if (can_read_all_group_messages) object.set("can_read_all_group_messages", true);
            if (supports_inline_queries) object.set("supports_inline_queries", true);
            if (can_connect_to_business) object.set("can_connect_to_business", true);
            return object;
        }
    };

    // A private chat, group, supergroup or channel (Bot API Chat)
    struct chat {
        std::int64_t id {0};
        chat_type type {chat_type::unknown};
        std::optional<std::string> title;
        std::optional<std::string> username;
        std::string first_name;
        std::optional<std::string> last_name;
        bool is_forum {false};
        std::optional<std::string> type_name;

        static chat from_json(const json::value& value) {
            chat result;
            result.id = detail::int_or(value, "id");
            result.type_name = detail::string_member(value, "type");
            if (result.type_name) result.type = parse_chat_type(*result.type_name);
            result.title = detail::string_member(value, "title");
            result.username = detail::string_member(value, "username");
            result.first_name = detail::string_or(value, "first_name");
            result.last_name = detail::string_member(value, "last_name");
            result.is_forum = detail::bool_or(value, "is_forum");
            return result;
        }

        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("id", id).set("type", std::string(result_type()));
            if (title) object.set("title", *title);
            if (username) object.set("username", *username);
            if (!first_name.empty()) object.set("first_name", first_name);
            if (last_name) object.set("last_name", *last_name);
            if (is_forum) object.set("is_forum", true);
            return object;
        }

        [[nodiscard]] std::string_view result_type() const {
            if (type != chat_type::unknown) return chat_type_name(type);
            return type_name ? std::string_view(*type_name) : chat_type_name(chat_type::unknown);
        }
    };

    // One size of a photo; a photo message carries the list of sizes (see message::photo_best)
    struct photo_size {
        std::string file_id;
        std::string file_unique_id;
        int width {0};
        int height {0};
        std::optional<std::int64_t> file_size;

        static photo_size from_json(const json::value& value) {
            photo_size result;
            result.file_id = detail::string_or(value, "file_id");
            result.file_unique_id = detail::string_or(value, "file_unique_id");
            result.width = static_cast<int>(detail::int_or(value, "width"));
            result.height = static_cast<int>(detail::int_or(value, "height"));
            result.file_size = detail::int_member(value, "file_size");
            return result;
        }
    };

    // A file attached to a message (Bot API Document)
    struct document {
        std::string file_id;
        std::string file_unique_id;
        std::string file_name;
        std::optional<std::string> mime_type;
        std::optional<std::int64_t> file_size;

        static document from_json(const json::value& value) {
            document result;
            result.file_id = detail::string_or(value, "file_id");
            result.file_unique_id = detail::string_or(value, "file_unique_id");
            result.file_name = detail::string_or(value, "file_name");
            result.mime_type = detail::string_member(value, "mime_type");
            result.file_size = detail::int_member(value, "file_size");
            return result;
        }

        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("file_id", file_id).set("file_unique_id", file_unique_id).set("file_name", file_name);
            if (mime_type) object.set("mime_type", *mime_type);
            if (file_size) object.set("file_size", *file_size);
            return object;
        }
    };

    // A geographical point (Bot API Location)
    struct location {
        double longitude {0.0};
        double latitude {0.0};
        std::optional<double> horizontal_accuracy;

        static location from_json(const json::value& value) {
            location result;
            if (const auto* v = detail::member(value, "longitude"); v && detail::is_numeric(*v)) result.longitude = v->as_float();
            if (const auto* v = detail::member(value, "latitude"); v && detail::is_numeric(*v)) result.latitude = v->as_float();
            if (const auto* v = detail::member(value, "horizontal_accuracy"); v && detail::is_numeric(*v))
                result.horizontal_accuracy = v->as_float();
            return result;
        }

        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("longitude", longitude).set("latitude", latitude);
            if (horizontal_accuracy) object.set("horizontal_accuracy", *horizontal_accuracy);
            return object;
        }
    };

    // A phone contact shared by the user (Bot API Contact)
    struct contact {
        std::string phone_number;
        std::string first_name;
        std::optional<std::string> last_name;
        std::optional<std::int64_t> user_id;
        std::optional<std::string> vcard;

        static contact from_json(const json::value& value) {
            contact result;
            result.phone_number = detail::string_or(value, "phone_number");
            result.first_name = detail::string_or(value, "first_name");
            result.last_name = detail::string_member(value, "last_name");
            result.user_id = detail::int_member(value, "user_id");
            result.vcard = detail::string_member(value, "vcard");
            return result;
        }

        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("phone_number", phone_number).set("first_name", first_name);
            if (last_name) object.set("last_name", *last_name);
            if (user_id) object.set("user_id", *user_id);
            if (vcard) object.set("vcard", *vcard);
            return object;
        }
    };

    // Formatting of a part of message text or caption (bold, link, custom_emoji, ...)
    struct message_entity {
        std::string type;
        int offset {0};
        int length {0};
        std::optional<std::string> url;
        std::optional<std::string> language;
        std::optional<std::string> custom_emoji_id;

        static message_entity from_json(const json::value& value) {
            message_entity result;
            result.type = detail::string_or(value, "type");
            result.offset = static_cast<int>(detail::int_or(value, "offset"));
            result.length = static_cast<int>(detail::int_or(value, "length"));
            result.url = detail::string_member(value, "url");
            result.language = detail::string_member(value, "language");
            result.custom_emoji_id = detail::string_member(value, "custom_emoji_id");
            return result;
        }

        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("type", type).set("offset", offset).set("length", length);
            if (url) object.set("url", *url);
            if (language) object.set("language", *language);
            if (custom_emoji_id) object.set("custom_emoji_id", *custom_emoji_id);
            return object;
        }
    };

    // web_app_data comes in a message when a user presses a reply keyboard button of type web_app
    struct web_app_data {
        std::string data;
        std::string button_text;

        static web_app_data from_json(const json::value& value) {
            web_app_data result;
            result.data = detail::string_or(value, "data");
            result.button_text = detail::string_or(value, "button_text");
            return result;
        }

        [[nodiscard]] json::object to_json() const { return json::object{{"data", data}, {"button_text", button_text}}; }
    };

    // A command of the bot menu (setMyCommands / getMyCommands)
    struct bot_command {
        std::string command;
        std::string description;

        static bot_command from_json(const json::value& value) {
            bot_command result;
            result.command = detail::string_or(value, "command");
            result.description = detail::string_or(value, "description");
            return result;
        }

        [[nodiscard]] json::object to_json() const {
            return json::object{{"command", command}, {"description", description}};
        }
    };

    // A member of a chat returned by getChatMember. The Bot API has several ChatMember subclasses with the same
    // fields below (status tells which one), so one struct keeps the common fields and the user.
    struct chat_member {
        std::string status;
        user user_info;
        std::optional<std::string> custom_title;
        bool is_anonymous {false};
        std::optional<std::int64_t> until_date;

        static chat_member from_json(const json::value& value) {
            chat_member result;
            result.status = detail::string_or(value, "status");
            if (const auto* user_value = detail::member(value, "user"); user_value && user_value->is_object())
                result.user_info = user::from_json(*user_value);
            result.custom_title = detail::string_member(value, "custom_title");
            result.is_anonymous = detail::bool_or(value, "is_anonymous");
            result.until_date = detail::int_member(value, "until_date");
            return result;
        }

        [[nodiscard]] const user& user() const { return user_info; }
    };

    // A change of a member's status in a chat (Bot API ChatMemberUpdated: my_chat_member / chat_member updates)
    struct chat_member_updated {
        chat chat_info;
        user from;
        std::int64_t date {0};
        chat_member old_chat_member;
        chat_member new_chat_member;

        static chat_member_updated from_json(const json::value& value) {
            chat_member_updated result;
            if (const auto* chat_value = detail::member(value, "chat"); chat_value && chat_value->is_object())
                result.chat_info = chat::from_json(*chat_value);
            if (const auto* from_value = detail::member(value, "from"); from_value && from_value->is_object())
                result.from = user::from_json(*from_value);
            result.date = detail::int_or(value, "date");
            if (const auto* old_value = detail::member(value, "old_chat_member");
                old_value && old_value->is_object())
                result.old_chat_member = chat_member::from_json(*old_value);
            if (const auto* new_value = detail::member(value, "new_chat_member");
                new_value && new_value->is_object())
                result.new_chat_member = chat_member::from_json(*new_value);
            return result;
        }
    };

    // A message of any chat (Bot API Message): text, caption, media, the Mini App data and the quoted message
    struct message {
        std::int64_t message_id {0};
        std::optional<std::int64_t> message_thread_id;
        std::optional<user> from;
        std::optional<chat> sender_chat;
        std::int64_t date {0};
        chat chat;
        std::optional<std::int64_t> edit_date;
        std::optional<std::string> text;
        std::optional<std::string> caption;
        std::vector<message_entity> entities;
        std::vector<message_entity> caption_entities;
        std::vector<photo_size> photo;
        std::optional<document> document;
        std::optional<location> location;
        std::optional<contact> contact;
        std::optional<web_app_data> web_app_data;
        std::shared_ptr<message> reply_to_message;
        std::optional<std::string> media_group_id;
        std::optional<std::string> author_signature;
        bool is_topic_message {false};
        bool has_protected_content {false};

        static message from_json(const json::value& value) {
            message result;
            result.message_id = detail::int_or(value, "message_id");
            result.message_thread_id = detail::int_member(value, "message_thread_id");
            if (const auto* from = detail::member(value, "from"); from && from->is_object())
                result.from = user::from_json(*from);
            if (const auto* sender = detail::member(value, "sender_chat"); sender && sender->is_object())
                result.sender_chat = chat::from_json(*sender);
            result.date = detail::int_or(value, "date");
            if (const auto* chat_value = detail::member(value, "chat"); chat_value && chat_value->is_object())
                result.chat = chat::from_json(*chat_value);
            result.edit_date = detail::int_member(value, "edit_date");
            result.text = detail::string_member(value, "text");
            result.caption = detail::string_member(value, "caption");
            if (auto entities = detail::array_member(value, "entities"); entities)
                for (const auto& item : *entities)
                    if (item.is_object()) result.entities.push_back(message_entity::from_json(item));
            if (auto entities = detail::array_member(value, "caption_entities"); entities)
                for (const auto& item : *entities)
                    if (item.is_object()) result.caption_entities.push_back(message_entity::from_json(item));
            if (auto photos = detail::array_member(value, "photo"); photos)
                for (const auto& item : *photos)
                    if (item.is_object()) result.photo.push_back(photo_size::from_json(item));
            if (const auto* doc = detail::member(value, "document"); doc && doc->is_object())
                result.document = document::from_json(*doc);
            if (const auto* loc = detail::member(value, "location"); loc && loc->is_object())
                result.location = location::from_json(*loc);
            if (const auto* c = detail::member(value, "contact"); c && c->is_object())
                result.contact = contact::from_json(*c);
            if (const auto* app = detail::member(value, "web_app_data"); app && app->is_object())
                result.web_app_data = web_app_data::from_json(*app);
            if (const auto* reply = detail::member(value, "reply_to_message"); reply && reply->is_object())
                result.reply_to_message = std::make_shared<message>(from_json(*reply));
            result.media_group_id = detail::string_member(value, "media_group_id");
            result.author_signature = detail::string_member(value, "author_signature");
            result.is_topic_message = detail::bool_or(value, "is_topic_message");
            result.has_protected_content = detail::bool_or(value, "has_protected_content");
            return result;
        }

        [[nodiscard]] std::int64_t chat_id() const noexcept { return chat.id; }
        [[nodiscard]] std::int64_t sender_id() const noexcept { return from ? from->id : 0; }
        [[nodiscard]] bool is_private() const noexcept { return chat.type == chat_type::private_chat; }
        [[nodiscard]] std::string text_or_empty() const { return text.value_or(""); }
        [[nodiscard]] std::string caption_or_empty() const { return caption.value_or(""); }
        [[nodiscard]] std::string document_file_id() const { return document ? document->file_id : std::string(); }
        // The largest size of a photo message (the list is sorted by size by Telegram), nullptr if there is none
        [[nodiscard]] const photo_size* photo_best() const {
            if (photo.empty()) return nullptr;
            const photo_size* best = &photo.front();
            for (const auto& item : photo)
                if (item.width * item.height > best->width * best->height) best = &item;
            return best;
        }
        [[nodiscard]] std::string photo_file_id() const {
            const photo_size* best = photo_best();
            return best ? best->file_id : std::string();
        }

        // Serializes the modeled message fields (entities, document, location, contact, web_app_data, reply, ...);
        // media kinds that have no dedicated member in this struct (sticker, video, audio, poll, ...) are omitted.
        [[nodiscard]] json::object to_json() const {
            json::object object;
            object.set("message_id", message_id).set("date", date).set("chat", chat.to_json());
            if (message_thread_id) object.set("message_thread_id", *message_thread_id);
            if (from) object.set("from", from->to_json());
            if (sender_chat) object.set("sender_chat", sender_chat->to_json());
            if (edit_date) object.set("edit_date", *edit_date);
            if (text) object.set("text", *text);
            if (caption) object.set("caption", *caption);
            if (!entities.empty()) {
                json::array list;
                for (const auto& item : entities) list.push_back(item.to_json());
                object.set("entities", std::move(list));
            }
            if (!caption_entities.empty()) {
                json::array list;
                for (const auto& item : caption_entities) list.push_back(item.to_json());
                object.set("caption_entities", std::move(list));
            }
            if (!photo.empty()) {
                json::array items;
                for (const auto& item : photo) {
                    json::object p;
                    p.set("file_id", item.file_id).set("file_unique_id", item.file_unique_id)
                     .set("width", item.width).set("height", item.height);
                    if (item.file_size) p.set("file_size", *item.file_size);
                    items.push_back(std::move(p));
                }
                object.set("photo", std::move(items));
            }
            if (document) object.set("document", document->to_json());
            if (location) object.set("location", location->to_json());
            if (contact) object.set("contact", contact->to_json());
            if (web_app_data) object.set("web_app_data", web_app_data->to_json());
            if (reply_to_message) object.set("reply_to_message", reply_to_message->to_json());
            if (media_group_id) object.set("media_group_id", *media_group_id);
            if (author_signature) object.set("author_signature", *author_signature);
            if (is_topic_message) object.set("is_topic_message", true);
            if (has_protected_content) object.set("has_protected_content", true);
            return object;
        }
    };

    // A click on an inline keyboard button (Bot API CallbackQuery)
    struct callback_query {
        std::string id;
        user from;
        std::optional<std::string> chat_instance;
        std::optional<message> message;
        std::optional<std::string> inline_message_id;
        std::optional<std::string> data;
        std::optional<std::string> game_short_name;

        static callback_query from_json(const json::value& value) {
            callback_query result;
            result.id = detail::string_or(value, "id");
            if (const auto* from_value = detail::member(value, "from"); from_value && from_value->is_object())
                result.from = user::from_json(*from_value);
            result.chat_instance = detail::string_member(value, "chat_instance");
            if (const auto* msg = detail::member(value, "message"); msg && msg->is_object())
                result.message = message::from_json(*msg);
            result.inline_message_id = detail::string_member(value, "inline_message_id");
            result.data = detail::string_member(value, "data");
            result.game_short_name = detail::string_member(value, "game_short_name");
            return result;
        }
    };

    // A query typed in the inline mode of the bot (Bot API InlineQuery)
    struct inline_query {
        std::string id;
        user from;
        std::string query;
        std::string offset;
        std::optional<std::string> chat_type;
        std::optional<location> location;

        static inline_query from_json(const json::value& value) {
            inline_query result;
            result.id = detail::string_or(value, "id");
            if (const auto* from_value = detail::member(value, "from"); from_value && from_value->is_object())
                result.from = user::from_json(*from_value);
            result.query = detail::string_or(value, "query");
            result.offset = detail::string_or(value, "offset");
            result.chat_type = detail::string_member(value, "chat_type");
            if (const auto* loc = detail::member(value, "location"); loc && loc->is_object())
                result.location = location::from_json(*loc);
            return result;
        }
    };

    // A result the user selected from the inline query answers (Bot API ChosenInlineResult)
    struct chosen_inline_result {
        std::string result_id;
        user from;
        std::optional<std::string> query;
        std::optional<std::string> inline_message_id;

        static chosen_inline_result from_json(const json::value& value) {
            chosen_inline_result result;
            result.result_id = detail::string_or(value, "result_id");
            if (const auto* from_value = detail::member(value, "from"); from_value && from_value->is_object())
                result.from = user::from_json(*from_value);
            result.query = detail::string_member(value, "query");
            result.inline_message_id = detail::string_member(value, "inline_message_id");
            return result;
        }
    };

    // Telegram asks the bot to confirm a payment before it is charged (Bot API PreCheckoutQuery)
    struct pre_checkout_query {
        std::string id;
        user from;
        std::string currency;
        std::int64_t total_amount {0};
        std::string invoice_payload;

        static pre_checkout_query from_json(const json::value& value) {
            pre_checkout_query result;
            result.id = detail::string_or(value, "id");
            if (const auto* from_value = detail::member(value, "from"); from_value && from_value->is_object())
                result.from = user::from_json(*from_value);
            result.currency = detail::string_or(value, "currency");
            result.total_amount = detail::int_or(value, "total_amount");
            result.invoice_payload = detail::string_or(value, "invoice_payload");
            return result;
        }
    };

    // An incoming update. Exactly one of the optional payloads is set for the types the library models; raw keeps
    // the whole JSON for a forward-compatible access to fields that have no dedicated member yet.
    struct update {
        std::int64_t update_id {0};
        std::optional<::ashprenger::telegram::message> message;
        std::optional<::ashprenger::telegram::message> edited_message;
        std::optional<::ashprenger::telegram::message> channel_post;
        std::optional<::ashprenger::telegram::message> edited_channel_post;
        std::optional<::ashprenger::telegram::callback_query> callback_query;
        std::optional<::ashprenger::telegram::inline_query> inline_query;
        std::optional<::ashprenger::telegram::chosen_inline_result> chosen_inline_result;
        std::optional<::ashprenger::telegram::pre_checkout_query> pre_checkout_query;
        std::optional<chat_member_updated> my_chat_member;
        std::optional<chat_member_updated> chat_member;
        json::value raw {json::value::empty_object()};

        [[nodiscard]] std::string_view kind() const {
            if (message) return "message";
            if (edited_message) return "edited_message";
            if (channel_post) return "channel_post";
            if (edited_channel_post) return "edited_channel_post";
            if (callback_query) return "callback_query";
            if (inline_query) return "inline_query";
            if (chosen_inline_result) return "chosen_inline_result";
            if (pre_checkout_query) return "pre_checkout_query";
            if (my_chat_member) return "my_chat_member";
            if (chat_member) return "chat_member";
            return "unknown";
        }

        // The message of the update (message, edited_message, channel_post, edited_channel_post), if any
        [[nodiscard]] const ::ashprenger::telegram::message* as_message() const {
            if (message) return &*message;
            if (edited_message) return &*edited_message;
            if (channel_post) return &*channel_post;
            if (edited_channel_post) return &*edited_channel_post;
            return nullptr;
        }

        // The author of the update for the update kinds that carry a user, nullptr otherwise
        [[nodiscard]] const ::ashprenger::telegram::user* user() const {
            if (const auto* msg = as_message()) return msg->from ? &*msg->from : nullptr;
            if (callback_query) return &callback_query->from;
            if (inline_query) return &inline_query->from;
            if (chosen_inline_result) return &chosen_inline_result->from;
            if (pre_checkout_query) return &pre_checkout_query->from;
            if (my_chat_member) return &my_chat_member->from;
            if (chat_member) return &chat_member->from;
            return nullptr;
        }

        [[nodiscard]] std::int64_t chat_id() const {
            if (callback_query && callback_query->message) return callback_query->message->chat.id;
            if (const auto* msg = as_message()) return msg->chat.id;
            if (my_chat_member) return my_chat_member->chat_info.id;
            if (chat_member) return chat_member->chat_info.id;
            return 0;
        }

        static update from_json(const json::value& value) {
            update result;
            result.update_id = detail::int_or(value, "update_id");
            result.raw = value;
            if (const auto* msg = detail::member(value, "message"); msg && msg->is_object())
                result.message = message::from_json(*msg);
            if (const auto* msg = detail::member(value, "edited_message"); msg && msg->is_object())
                result.edited_message = message::from_json(*msg);
            if (const auto* msg = detail::member(value, "channel_post"); msg && msg->is_object())
                result.channel_post = message::from_json(*msg);
            if (const auto* msg = detail::member(value, "edited_channel_post"); msg && msg->is_object())
                result.edited_channel_post = message::from_json(*msg);
            if (const auto* cb = detail::member(value, "callback_query"); cb && cb->is_object())
                result.callback_query = callback_query::from_json(*cb);
            if (const auto* iq = detail::member(value, "inline_query"); iq && iq->is_object())
                result.inline_query = inline_query::from_json(*iq);
            if (const auto* chosen = detail::member(value, "chosen_inline_result"); chosen && chosen->is_object())
                result.chosen_inline_result = chosen_inline_result::from_json(*chosen);
            if (const auto* checkout = detail::member(value, "pre_checkout_query"); checkout && checkout->is_object())
                result.pre_checkout_query = pre_checkout_query::from_json(*checkout);
            if (const auto* my_member = detail::member(value, "my_chat_member"); my_member && my_member->is_object())
                result.my_chat_member = chat_member_updated::from_json(*my_member);
            if (const auto* member = detail::member(value, "chat_member"); member && member->is_object())
                result.chat_member = chat_member_updated::from_json(*member);
            return result;
        }
    };

    // The result of getFile: where the file is stored on the Bot API server. Download URL:
    // https://api.telegram.org/file/bot<token>/<file_path>
    struct file {
        std::string file_id;
        std::string file_unique_id;
        std::optional<std::int64_t> file_size;
        std::optional<std::string> file_path;

        static file from_json(const json::value& value) {
            file result;
            result.file_id = detail::string_or(value, "file_id");
            result.file_unique_id = detail::string_or(value, "file_unique_id");
            result.file_size = detail::int_member(value, "file_size");
            result.file_path = detail::string_member(value, "file_path");
            return result;
        }
    };

    // A parsed command of a message text: "/start@MyBot arg1 arg2". args keeps the arguments separated by spaces
    // with quotes respected ("a \"b c\"" gives "b c").
    struct command {
        std::string name;       // without '/' and without "@bot"
        std::string mention;    // the bot name after '@', empty when not addressed
        std::vector<std::string> args;
        std::string raw_text;

        [[nodiscard]] bool is_command() const { return !name.empty(); }
    };

    namespace detail {
        inline std::string to_lower_ascii(std::string text) {
            for (char& c : text)
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            return text;
        }
    }

    // Parses a Telegram command. Only messages whose text starts with '/' give a command.
    inline command parse_command(const std::string_view text) {
        command result;
        result.raw_text = std::string(text);
        if (text.empty() || text.front() != '/') return result;

        std::size_t pos = 1;
        const auto name_end = text.find_first_of(" \t\r\n", pos);
        std::string head(text.substr(pos, name_end == std::string_view::npos ? std::string_view::npos : name_end - pos));
        if (head.empty()) return result;
        pos = name_end == std::string_view::npos ? text.size() : name_end;

        const auto at = head.find('@');
        if (at != std::string::npos) {
            result.mention = head.substr(at + 1);
            head.resize(at);
        }
        if (head.empty()) return result;
        result.name = detail::to_lower_ascii(head);

        // Arguments: split by spaces with support for double quotes
        while (pos < text.size()) {
            while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n'))
                ++pos;
            if (pos >= text.size()) break;
            std::string arg;
            bool quoted = false;
            while (pos < text.size()) {
                const char c = text[pos];
                if (c == '"') {
                    quoted = !quoted;
                    ++pos;
                    continue;
                }
                if (!quoted && (c == ' ' || c == '\t' || c == '\r' || c == '\n')) break;
                if (c == '\\' && quoted && pos + 1 < text.size()) {
                    arg.push_back(text[pos + 1]);
                    pos += 2;
                    continue;
                }
                arg.push_back(c);
                ++pos;
            }
            result.args.push_back(std::move(arg));
        }
        return result;
    }

    // Convenience overload for a message without text: returns an empty command
    inline command parse_command(const message& msg) {
        if (!msg.text) return {};
        return parse_command(*msg.text);
    }

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_TYPES_HPP
