// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Errors of the Telegram component: the category of the transport/API errors and the error passed to callbacks.

#ifndef ASHPRENGER_TELEGRAM_ERROR_HPP
#define ASHPRENGER_TELEGRAM_ERROR_HPP

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <boost/asio/any_io_executor.hpp>
#include <boost/system/error_code.hpp>

#include <ashprenger/json.hpp>

namespace ashprenger::telegram {

    namespace asio = boost::asio;
    using boost::system::error_code;

    // The reasons produced by the library itself. Telegram's own error_code and description are kept in
    // telegram::error::api_code/description/parameters (errc::api_error).
    enum class errc {
        api_error = 1,              // the Bot API answered with "ok": false (see error::api_code, description)
        http_error,                 // a non-2xx HTTP answer that is not a Bot API error object
        invalid_response,           // the body is not JSON or is not an object
        invalid_base_url,           // api_options::base_url is not http(s)://host[:port][/path]
        empty_token,                // the bot token is empty
        missing_token,              // the bot token is empty (alias kept for convenience)
        request_timeout,            // the request did not finish in time
        payload_too_large,          // the body exceeds http_client_options::max_response_size
        server_error,               // the HTTP server failed to bind/accept
        file_error,                 // a local file could not be read or written
        invalid_request,            // the HTTP request has an invalid method, target, header or URL path
        internal_error,             // an unexpected internal exception (e.g. inside a screen session task)
    };

    // The Boost.System error category of the component; make_error_code(errc) attaches it to a value.
    class error_category_impl final : public boost::system::error_category {
    public:
        [[nodiscard]] const char* name() const noexcept override { return "ashprenger.telegram"; }

        [[nodiscard]] std::string message(const int value) const override {
            switch (static_cast<errc>(value)) {
                case errc::api_error: return "Telegram Bot API returned an error.";
                case errc::http_error: return "HTTP error.";
                case errc::invalid_response: return "Invalid response from the Telegram Bot API.";
                case errc::invalid_base_url: return "Invalid base URL.";
                case errc::empty_token: return "The bot token is empty.";
                case errc::missing_token: return "The bot token is empty.";
                case errc::request_timeout: return "The request timed out.";
                case errc::payload_too_large: return "The response body is too large.";
                case errc::server_error: return "The HTTP server error.";
                case errc::file_error: return "The file operation failed.";
                case errc::invalid_request: return "The HTTP request is invalid.";
                case errc::internal_error: return "An internal error occurred.";
            }
            return "Unknown Telegram error.";
        }
    };

    inline const boost::system::error_category& error_category() {
        static const error_category_impl instance;
        return instance;
    }

    inline error_code make_error_code(const errc value) {
        return {static_cast<int>(value), error_category()};
    }

    // One error passed to every callback of the component. ok() is true when there is neither a transport error nor
    // an API error. For a Bot API error code == errc::api_error and api_code/description/parameters hold the members
    // of Telegram's response object, e.g. api_code == 429 and parameters.retry_after == 3.
    struct error {
        error_code code {};
        int api_code {0};
        std::string description;
        json::value parameters {json::value::empty_object()};

        // true when there is neither a transport error nor a Bot API error
        [[nodiscard]] bool ok() const noexcept { return !code && api_code == 0; }
        // Convenience: if (err) means "an error happened"
        explicit operator bool() const noexcept { return !ok(); }

        // Short category message of the transport code
        [[nodiscard]] std::string kind() const { return code.message(); }

        // Human-readable message: the transport message and/or Telegram's description
        [[nodiscard]] std::string message() const {
            std::string result;
            if (code) result.append(code.message());
            if (!description.empty()) {
                if (!result.empty()) result.append(": ");
                result.append(description);
            }
            if (result.empty()) result = "Unknown Telegram error";
            return result;
        }

        // Shortcut for the Telegram answer 429 Too Many Requests: parameters.retry_after
        [[nodiscard]] std::optional<int> retry_after() const {
            if (parameters.is_object()) return parameters.try_get<int>("retry_after").first;
            return std::nullopt;
        }

        // Shortcut for migrate_to_chat_id of a supergroup migration
        [[nodiscard]] std::optional<std::int64_t> migrate_to_chat_id() const {
            if (parameters.is_object()) return parameters.try_get<std::int64_t>("migrate_to_chat_id").first;
            return std::nullopt;
        }

        // Builds an error from a transport/streams error code
        static error from_code(const error_code& ec) {
            error e;
            e.code = ec;
            e.description = ec ? ec.message() : std::string();
            return e;
        }

        // Builds an error from a "ok": false answer of the Bot API
        static error from_api(const int api_code, std::string description, json::value parameters = json::value::empty_object()) {
            error e;
            e.code = make_error_code(errc::api_error);
            e.api_code = api_code;
            e.description = std::move(description);
            e.parameters = std::move(parameters);
            return e;
        }
    };

    // Thrown by the optional blocking and coroutine adapters (sync::*, awaitable::*); the asynchronous API keeps
    // reporting errors through the callback argument.
    class error_exception : public std::runtime_error {
    public:
        explicit error_exception(error details)
            : std::runtime_error(details.message()), details_(std::move(details)) {}

        [[nodiscard]] const error& details() const noexcept { return details_; }
        [[nodiscard]] int api_code() const noexcept { return details_.api_code; }
        [[nodiscard]] const error_code& code() const noexcept { return details_.code; }

    private:
        error details_;
    };

} // namespace ashprenger::telegram

namespace boost::system {
    template <> struct is_error_code_enum<ashprenger::telegram::errc> : std::true_type {};
}

#endif //ASHPRENGER_TELEGRAM_ERROR_HPP
