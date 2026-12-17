// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// HTTP helpers for Telegram Mini App backends: request authentication guard, JSON errors, web_app buttons and menus.

#ifndef ASHPRENGER_TELEGRAM_MINI_APP_HTTP_HPP
#define ASHPRENGER_TELEGRAM_MINI_APP_HTTP_HPP

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "api.hpp"
#include "builders.hpp"
#include "http_server.hpp"
#include "mini_app.hpp"

namespace ashprenger::telegram::mini_app {

    // The JSON error body of a Mini App backend: {"ok":false,"error_code":code,"description":...}
    inline json::object error_json(const int code, const std::string& description) {
        json::object body;
        body.set("ok", false).set("error_code", code).set("description", description);
        return body;
    }

    // An HTTP JSON error response with the given status (usually 401 for an invalid initData)
    inline http_response unauthorized(const int code, const std::string& description) {
        return http_response::json(code, error_json(code, description));
    }

    // Reads X-Telegram-Init-Data (or Authorization: tma ...) from the request and validates it with the bot token.
    // On failure error is mini_app::errc::missing_init_data or one of validate_init_data() errors; user is absent too.
    inline validation_result authenticate_request(const http_request& request, const std::string_view token,
        const validation_options& options = {}) {
        const auto raw = request.mini_app_init_data();
        if (!raw || raw->empty()) {
            validation_result result;
            result.error = make_error_code(errc::missing_init_data);
            return result;
        }
        return validate_init_data(*raw, token, options);
    }

    // The result of authenticate(): an error code or initData with a user
    struct auth_result {
        boost::system::error_code error;
        init_data data;

        [[nodiscard]] bool ok() const noexcept { return !error && data.user.has_value(); }
        explicit operator bool() const noexcept { return ok(); }
    };

    // Validates the initData and additionally requires the "user" field to be present
    inline auth_result authenticate(const http_request& request, const std::string_view token,
        const validation_options& options = {}) {
        auth_result result;
        const auto validated = authenticate_request(request, token, options);
        if (!validated.ok()) {
            result.error = validated.error;
            return result;
        }
        if (!validated.data.user) {
            result.error = make_error_code(errc::invalid_field_json);
            result.data = validated.data;
            return result;
        }
        result.data = validated.data;
        return result;
    }

    // Handler of a route that requires a valid Mini App initData. Returns 401 with a JSON error on failure.
    using authenticated_handler = std::function<void(const http_request&, const init_data&, http_server::respond_cb)>;

    // Wraps a route handler so that the handler runs only for a request with a valid initData; otherwise the client
    // gets 401 with a JSON error. The validated initData is passed to the handler.
    inline http_server::route_handler with_user(std::string token, validation_options options,
        authenticated_handler handler) {
        return [token = std::move(token), options = std::move(options), handler = std::move(handler)](
                   const http_request& request, http_server::respond_cb respond) {
            const auto auth = authenticate(request, token, options);
            if (!auth) {
                std::string description = auth.error.message();
                if (auth.error == make_error_code(errc::invalid_field_json) && !auth.data.user)
                    description = "initData has no user";
                respond(unauthorized(401, "Invalid initData: " + description));
                return;
            }
            handler(request, auth.data, std::move(respond));
        };
    }

    inline http_server::route_handler with_user(std::string token, authenticated_handler handler) {
        validation_options options;
        options.max_age = std::chrono::seconds(86400);
        return with_user(std::move(token), options, std::move(handler));
    }

    // Serves a directory as a Mini App frontend (index.html for "/")
    inline void serve(http_server& server, const std::string_view url_prefix, std::filesystem::path directory) {
        server.serve_static(std::string(url_prefix), std::move(directory));
    }

    // Inline/reply keyboard buttons and menu button that open a Mini App
    inline inline_keyboard_button web_app_button(const std::string_view text, const std::string_view url) {
        return builders::web_app_button(text, url);
    }

    inline keyboard_button reply_web_app_button(const std::string_view text, const std::string_view url) {
        return builders::reply_web_app_button(text, url);
    }

    // The menu button JSON that opens the Mini App at url
    inline json::object menu_button(const std::string_view text, const std::string_view url) {
        return menu_button_web_app {std::string(text), {std::string(url)}}.to_json();
    }

    // Sets the menu button of the bot (or of a chat) to a Mini App
    inline void set_menu_button(const std::shared_ptr<api>& tg, std::string text, std::string url,
        const api::bool_cb& callback = {}) {
        if (!tg) return;
        tg->set_chat_menu_button(menu_button(text, url), callback);
    }

    // An inline query article result (HTML parse mode by default)
    inline json::object article(const std::string& id, const std::string& title, const std::string& message_text,
        const std::string& description = {}, const parse_mode mode = parse_mode::html) {
        return builders::inline_result::article(id, title, message_text, description, mode);
    }

} // namespace ashprenger::telegram::mini_app

#endif //ASHPRENGER_TELEGRAM_MINI_APP_HTTP_HPP
