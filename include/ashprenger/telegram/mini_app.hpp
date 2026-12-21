// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Telegram Mini Apps: parsing and validation of WebApp initData (HMAC-SHA256 with the bot token and Ed25519
// third-party validation), the user/chat of the Mini App session, and helpers for start/query parameters.

#ifndef ASHPRENGER_TELEGRAM_MINI_APP_HPP
#define ASHPRENGER_TELEGRAM_MINI_APP_HPP

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <boost/system/error_code.hpp>

#include "crypto.hpp"
#include "types.hpp"

namespace ashprenger::telegram::mini_app {

    // Telegram's public keys for third-party validation (the "signature" field of initData); the hex string is
    // decoded to 32 bytes by verify_init_data_signature()
    inline constexpr std::string_view telegram_production_public_key =
        "e7bf03a2fa4602af4580703d88dda5bb59f32ed8b02a56c187fe7d34caed242d";
    inline constexpr std::string_view telegram_test_public_key =
        "40055058a4ee38156a06562e52eece92a771bcd8346a8c4615cb7376eddf72ec";

    enum class errc {
        malformed_query = 1,       // bad % escape, duplicate field, no '='
        missing_hash,              // there is no "hash" field
        invalid_hash,              // the hex is malformed or the HMAC does not match
        empty_token,               // the bot token is empty
        missing_auth_date,         // there is no "auth_date" or it is not a number
        expired,                   // auth_date is older than validation_options::max_age
        auth_date_in_future,       // auth_date is ahead of now by more than the allowed clock skew
        invalid_field_json,        // "user" / "chat" / "receiver" is not valid JSON of the expected object
        missing_signature,         // there is no "signature" field
        invalid_signature,         // the Ed25519 signature or the public key is malformed / does not verify
        missing_init_data,         // the HTTP request has no X-Telegram-Init-Data / Authorization: tma header
    };

    class error_category_impl final : public boost::system::error_category {
    public:
        [[nodiscard]] const char* name() const noexcept override { return "ashprenger.telegram.mini_app"; }

        [[nodiscard]] std::string message(const int value) const override {
            switch (static_cast<errc>(value)) {
                case errc::malformed_query: return "Malformed initData query string.";
                case errc::missing_hash: return "The hash field is missing.";
                case errc::invalid_hash: return "The hash of initData does not match the bot token.";
                case errc::empty_token: return "The bot token is empty.";
                case errc::missing_auth_date: return "The auth_date field is missing or invalid.";
                case errc::expired: return "The initData is too old.";
                case errc::auth_date_in_future: return "auth_date is in the future.";
                case errc::invalid_field_json: return "A JSON field of initData is invalid.";
                case errc::missing_signature: return "The signature field is missing.";
                case errc::invalid_signature: return "The Ed25519 signature does not verify.";
                case errc::missing_init_data: return "The request has no Telegram Mini App initData.";
            }
            return "Unknown Mini App error.";
        }
    };

    inline const boost::system::error_category& error_category() {
        static const error_category_impl instance;
        return instance;
    }

    inline boost::system::error_code make_error_code(const errc value) {
        return {static_cast<int>(value), error_category()};
    }

    struct validation_options {
        // The maximum age of auth_date. Zero or negative disables the check; check_auth_date does it explicitly.
        std::chrono::seconds max_age {86400};
        bool check_auth_date {true};
        // Allowed clock skew for auth_date in the future
        std::chrono::seconds clock_skew {60};
        // For deterministic tests; 0 means the system clock
        std::int64_t now_seconds {0};
        bool parse_json_fields {true};
    };

    struct init_data {
        std::string hash;
        std::string signature;
        std::optional<std::string> query_id;
        std::optional<std::string> chat_type;
        std::optional<std::string> chat_instance;
        std::optional<std::string> start_param;
        std::optional<::ashprenger::telegram::user> user;
        std::optional<::ashprenger::telegram::user> receiver;
        std::optional<chat> chat;
        std::optional<std::int64_t> auth_date;
        std::optional<std::int64_t> can_send_after;
        std::map<std::string, std::string> fields;

        [[nodiscard]] std::optional<std::string> field(const std::string_view name) const {
            const auto it = fields.find(std::string(name));
            if (it == fields.end()) return std::nullopt;
            return it->second;
        }

        // data-check-string: all fields except "hash" and "signature", sorted by name, "key=value" joined by '\n'
        [[nodiscard]] std::string data_check_string() const {
            std::string result;
            for (const auto& [key, value] : fields) {
                if (key == "hash" || key == "signature") continue;
                if (!result.empty()) result.push_back('\n');
                result.append(key);
                result.push_back('=');
                result.append(value);
            }
            return result;
        }
    };

    struct validation_result {
        boost::system::error_code error;
        init_data data;

        [[nodiscard]] bool ok() const noexcept { return !error; }
        explicit operator bool() const noexcept { return !error; }

        [[nodiscard]] std::string message() const { return error ? error.message() : std::string("ok"); }
    };

    // URL form decoding: '+' is a space, %XX bytes are decoded; the result is raw UTF-8.
    // Returns nullopt for an incomplete or invalid % escape.
    inline std::optional<std::string> form_decode(const std::string_view input) {
        auto hex = [](const char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        std::string result;
        result.reserve(input.size());
        for (std::size_t i = 0; i < input.size(); ++i) {
            const char c = input[i];
            if (c == '+') {
                result.push_back(' ');
            } else if (c == '%') {
                if (i + 2 >= input.size()) return std::nullopt;
                const int high = hex(input[i + 1]);
                const int low = hex(input[i + 2]);
                if (high < 0 || low < 0) return std::nullopt;
                result.push_back(static_cast<char>((high << 4) | low));
                i += 2;
            } else {
                result.push_back(c);
            }
        }
        return result;
    }

    // Form encoding for building an initData string in tests/tools; not percent-encoded: A-Z a-z 0-9 - _ . ~
    inline std::string form_encode(const std::string_view input) {
        static constexpr char digits[] = "0123456789ABCDEF";
        std::string result;
        result.reserve(input.size());
        for (const unsigned char c : input) {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                c == '.' || c == '~') {
                result.push_back(static_cast<char>(c));
            } else {
                result.push_back('%');
                result.push_back(digits[c >> 4]);
                result.push_back(digits[c & 0x0F]);
            }
        }
        return result;
    }

    namespace detail {
        struct parsed_fields {
            std::map<std::string, std::string> fields;
            boost::system::error_code error;
        };

        // Splits "key=value&..." into a sorted map; duplicate keys, missing '=' or bad escapes are malformed_query
        inline parsed_fields parse_fields(const std::string_view raw) {
            parsed_fields result;
            if (raw.empty()) {
                result.error = make_error_code(errc::malformed_query);
                return result;
            }
            std::size_t pos = 0;
            while (pos <= raw.size()) {
                const auto amp = raw.find('&', pos);
                const auto part = raw.substr(pos, amp == std::string_view::npos ? std::string_view::npos : amp - pos);
                if (part.empty()) {
                    result.error = make_error_code(errc::malformed_query);
                    return result;
                }
                const auto eq = part.find('=');
                if (eq == std::string_view::npos) {
                    result.error = make_error_code(errc::malformed_query);
                    return result;
                }
                auto key = form_decode(part.substr(0, eq));
                auto value = form_decode(part.substr(eq + 1));
                if (!key || !value || key->empty()) {
                    result.error = make_error_code(errc::malformed_query);
                    return result;
                }
                if (!result.fields.emplace(std::move(*key), std::move(*value)).second) {
                    result.error = make_error_code(errc::malformed_query);
                    return result;
                }
                if (amp == std::string_view::npos) break;
                pos = amp + 1;
            }
            if (result.fields.empty()) result.error = make_error_code(errc::malformed_query);
            return result;
        }

        // data_check_string: sorted fields joined as "key=value" with '\n'.
        // Bot hash validation excludes only "hash" (the "signature" field, when present, is included);
        // third-party Ed25519 validation excludes both "hash" and "signature".
        inline std::string check_string_from_fields(const std::map<std::string, std::string>& fields,
            const bool for_bot_hash = false) {
            std::string result;
            for (const auto& [key, value] : fields) {
                if (key == "hash") continue;
                if (!for_bot_hash && key == "signature") continue;
                if (!result.empty()) result.push_back('\n');
                result.append(key);
                result.push_back('=');
                result.append(value);
            }
            return result;
        }

        // Current time in seconds, or options.now_seconds for deterministic tests
        inline std::int64_t now_seconds(const validation_options& options) {
            if (options.now_seconds != 0) return options.now_seconds;
            return std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
        }

        // Parses auth_date and checks max_age / clock_skew according to validation_options
        inline boost::system::error_code check_auth_date(const std::map<std::string, std::string>& fields,
            const validation_options& options, std::optional<std::int64_t>& parsed) {
            const auto it = fields.find("auth_date");
            if (it != fields.end()) {
                try {
                    std::size_t used = 0;
                    const auto value = std::stoll(it->second, &used);
                    if (used == it->second.size()) parsed = value;
                    else if (options.check_auth_date) return make_error_code(errc::missing_auth_date);
                } catch (...) {
                    if (options.check_auth_date) return make_error_code(errc::missing_auth_date);
                }
            } else if (options.check_auth_date) {
                return make_error_code(errc::missing_auth_date);
            }
            if (!options.check_auth_date) return {};
            const auto now = now_seconds(options);
            if (options.max_age > std::chrono::seconds::zero() && now - *parsed > options.max_age.count())
                return make_error_code(errc::expired);
            if (*parsed - now > options.clock_skew.count())
                return make_error_code(errc::auth_date_in_future);
            return {};
        }

        // Fills init_data from the parsed fields: scalar members, auth_date and the JSON user/receiver/chat
        inline boost::system::error_code fill_init_data(const std::map<std::string, std::string>& fields,
            const validation_options& options, init_data& data) {
            data.fields = fields;
            if (const auto it = fields.find("hash"); it != fields.end()) data.hash = it->second;
            if (const auto it = fields.find("signature"); it != fields.end()) data.signature = it->second;
            if (const auto it = fields.find("query_id"); it != fields.end()) data.query_id = it->second;
            if (const auto it = fields.find("chat_type"); it != fields.end()) data.chat_type = it->second;
            if (const auto it = fields.find("chat_instance"); it != fields.end()) data.chat_instance = it->second;
            if (const auto it = fields.find("start_param"); it != fields.end()) data.start_param = it->second;

            if (const auto ec = check_auth_date(fields, options, data.auth_date); ec) return ec;
            if (const auto it = fields.find("can_send_after"); it != fields.end()) {
                try {
                    std::size_t used = 0;
                    const auto value = std::stoll(it->second, &used);
                    if (used != it->second.size()) return make_error_code(errc::invalid_field_json);
                    data.can_send_after = value;
                } catch (...) {
                    return make_error_code(errc::invalid_field_json);
                }
            }
            if (!options.parse_json_fields) return {};

            auto parse_object = [&fields](const std::string_view name, auto&& assign) -> boost::system::error_code {
                const auto it = fields.find(std::string(name));
                if (it == fields.end()) return {};
                try {
                    const auto value = json::parse_value(it->second);
                    if (!value.is_object()) return make_error_code(errc::invalid_field_json);
                    assign(value);
                } catch (const std::exception&) {
                    return make_error_code(errc::invalid_field_json);
                }
                return {};
            };

            if (const auto ec = parse_object("user", [&data](const json::value& value) {
                    data.user = user::from_json(value);
                }); ec) return ec;
            if (const auto ec = parse_object("receiver", [&data](const json::value& value) {
                    data.receiver = user::from_json(value);
                }); ec) return ec;
            if (const auto ec = parse_object("chat", [&data](const json::value& value) {
                    data.chat = chat::from_json(value);
                }); ec) return ec;
            return {};
        }
    } // namespace detail

    // Validates initData received in Telegram.WebApp.initData with the bot token:
    //   secret_key = HMAC_SHA256(key="WebAppData", data=bot_token)
    //   hash       = HMAC_SHA256(key=secret_key, data=data_check_string)
    // The check is constant-time. The user/chat JSON is parsed too when options.parse_json_fields is set.
    inline validation_result validate_init_data(const std::string_view raw_init_data, const std::string_view bot_token,
        const validation_options& options = {}) {
        validation_result result;
        if (bot_token.empty()) {
            result.error = make_error_code(errc::empty_token);
            return result;
        }
        const auto parsed = detail::parse_fields(raw_init_data);
        if (parsed.error) {
            result.error = parsed.error;
            return result;
        }
        const auto hash_it = parsed.fields.find("hash");
        if (hash_it == parsed.fields.end()) {
            result.error = make_error_code(errc::missing_hash);
            return result;
        }
        const auto provided = ::ashprenger::telegram::detail::hex_decode(hash_it->second);
        if (!provided || provided->size() != 32) {
            result.error = make_error_code(errc::invalid_hash);
            return result;
        }
        const std::string secret = ::ashprenger::telegram::detail::hmac_sha256("WebAppData", bot_token);
        const std::string expected = ::ashprenger::telegram::detail::hmac_sha256(secret, detail::check_string_from_fields(parsed.fields, true));
        if (!::ashprenger::telegram::detail::constant_time_equal(expected, *provided)) {
            result.error = make_error_code(errc::invalid_hash);
            return result;
        }
        result.error = detail::fill_init_data(parsed.fields, options, result.data);
        return result;
    }

    // Third-party validation: checks the Ed25519 "signature" field of initData with a public key (32 bytes in hex,
    // see telegram_production_public_key / telegram_test_public_key). The bot token is not needed.
    inline validation_result verify_init_data_signature(const std::string_view raw_init_data,
        const std::string_view public_key_hex, const validation_options& options = {}) {
        validation_result result;
        const auto parsed = detail::parse_fields(raw_init_data);
        if (parsed.error) {
            result.error = parsed.error;
            return result;
        }
        const auto signature_it = parsed.fields.find("signature");
        if (signature_it == parsed.fields.end()) {
            result.error = make_error_code(errc::missing_signature);
            return result;
        }
        const auto key = ::ashprenger::telegram::detail::hex_decode(public_key_hex);
        const auto signature = ::ashprenger::telegram::detail::base64url_decode(signature_it->second);
        if (!key || key->size() != 32 || !signature || signature->size() != 64) {
            result.error = make_error_code(errc::invalid_signature);
            return result;
        }
        const std::string data_check = detail::check_string_from_fields(parsed.fields);
        if (!::ashprenger::telegram::detail::ed25519_verify(*key, data_check, *signature)) {
            result.error = make_error_code(errc::invalid_signature);
            return result;
        }
        result.error = detail::fill_init_data(parsed.fields, options, result.data);
        return result;
    }

    // Returns the header value as initData; empty value gives nullopt
    inline std::optional<std::string> extract_raw_init_data(const std::string_view header_value) {
        if (header_value.empty()) return std::nullopt;
        return std::string(header_value);
    }

} // namespace ashprenger::telegram::mini_app

namespace boost::system {
    template <> struct is_error_code_enum<ashprenger::telegram::mini_app::errc> : std::true_type {};
}

#endif //ASHPRENGER_TELEGRAM_MINI_APP_HPP
