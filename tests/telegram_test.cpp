// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Tests of ashprenger::telegram: data model, keyboards, Mini App initData validation, HTTP client/server, Bot API
// client and the bot dispatcher (polling and webhook). Everything runs on the loopback: no network, no real bot.

#include <ashprenger/telegram.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>

namespace {
    using namespace ashprenger;
    using namespace ashprenger::telegram;
    namespace asio = boost::asio;
    using tcp = asio::ip::tcp;
    using boost::system::error_code;

    int failures = 0;

    void check(const bool condition, const std::string& name) {
        if (!condition) {
            ++failures;
            std::cout << "FAIL  " << name << std::endl;
        }
    }

    // One test: its own io_context and a watchdog, so a test that hangs fails instead of hanging the whole run
    class fixture {
    public:
        fixture() : watchdog_(context_) {
            watchdog_.expires_after(std::chrono::seconds(15));
            watchdog_.async_wait([this](const error_code& ec) {
                if (ec) return;
                timed_out_ = true;
                context_.stop();
            });
        }

        asio::io_context& io() { return context_; }

        void finish() {
            watchdog_.cancel();
            context_.stop();
        }

        void run() {
            context_.run();
            if (timed_out_) check(false, "watchdog: the test did not finish in 15 seconds");
        }

    private:
        asio::io_context context_;
        asio::steady_timer watchdog_;
        bool timed_out_ {false};
    };

    // Calls done(true) when the predicate becomes true, done(false) after timeout
    void wait_until(asio::io_context& io, const std::function<bool()>& predicate, const std::chrono::milliseconds timeout,
        std::function<void(bool)> done) {
        struct state {
            asio::steady_timer timer;
            std::chrono::steady_clock::time_point deadline;
            std::function<bool()> predicate;
            std::function<void(bool)> done;

            state(asio::io_context& context, const std::chrono::milliseconds limit,
                std::function<bool()> pred, std::function<void(bool)> finish)
                : timer(context), deadline(std::chrono::steady_clock::now() + limit),
                  predicate(std::move(pred)), done(std::move(finish)) {}

            void poll(const std::shared_ptr<state>& self) {
                if (predicate()) {
                    done(true);
                    return;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    done(false);
                    return;
                }
                timer.expires_after(std::chrono::milliseconds(10));
                timer.async_wait([self](const error_code& ec) {
                    if (!ec) self->poll(self);
                });
            }
        };
        auto s = std::make_shared<state>(io, timeout, predicate, std::move(done));
        s->poll(s);
    }

    // ---------------------------------------------------------------- independent crypto helpers of the tests
    std::string test_hmac_sha256(const std::string_view key, const std::string_view data) {
        unsigned char out[EVP_MAX_MD_SIZE];
        unsigned int length = 0;
        HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
            reinterpret_cast<const unsigned char*>(data.data()), data.size(), out, &length);
        return std::string(reinterpret_cast<const char*>(out), length);
    }

    std::string test_hex(const std::string_view bytes) {
        static constexpr char digits[] = "0123456789abcdef";
        std::string result;
        for (const unsigned char c : bytes) {
            result.push_back(digits[c >> 4]);
            result.push_back(digits[c & 15]);
        }
        return result;
    }

    std::string test_base64url(const std::string_view bytes) {
        static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        std::string result;
        std::size_t i = 0;
        while (i + 3 <= bytes.size()) {
            const unsigned b0 = static_cast<unsigned char>(bytes[i]);
            const unsigned b1 = static_cast<unsigned char>(bytes[i + 1]);
            const unsigned b2 = static_cast<unsigned char>(bytes[i + 2]);
            result.push_back(alphabet[(b0 >> 2) & 63]);
            result.push_back(alphabet[((b0 & 3) << 4) | ((b1 >> 4) & 15)]);
            result.push_back(alphabet[((b1 & 15) << 2) | ((b2 >> 6) & 3)]);
            result.push_back(alphabet[b2 & 63]);
            i += 3;
        }
        if (i < bytes.size()) {
            const unsigned b0 = static_cast<unsigned char>(bytes[i]);
            if (i + 1 == bytes.size()) {
                result.push_back(alphabet[(b0 >> 2) & 63]);
                result.push_back(alphabet[(b0 & 3) << 4]);
            } else {
                const unsigned b1 = static_cast<unsigned char>(bytes[i + 1]);
                result.push_back(alphabet[(b0 >> 2) & 63]);
                result.push_back(alphabet[((b0 & 3) << 4) | ((b1 >> 4) & 15)]);
                result.push_back(alphabet[(b1 & 15) << 2]);
            }
        }
        return result;
    }

    std::string check_string_from(const std::map<std::string, std::string>& fields) {
        std::string result;
        for (const auto& [key, value] : fields) {
            if (key == "hash" || key == "signature") continue;
            if (!result.empty()) result.push_back('\n');
            result.append(key).push_back('=');
            result.append(value);
        }
        return result;
    }

    std::string encode_query(const std::map<std::string, std::string>& fields) {
        std::string result;
        for (const auto& [key, value] : fields) {
            if (!result.empty()) result.push_back('&');
            result.append(mini_app::form_encode(key)).push_back('=');
            result.append(mini_app::form_encode(value));
        }
        return result;
    }

    // Builds initData the way Telegram does: hmac with the bot token
    std::string make_init_data(const std::string_view token, std::map<std::string, std::string> fields) {
        const std::string check = check_string_from(fields);
        const std::string secret = test_hmac_sha256("WebAppData", token);
        fields["hash"] = test_hex(test_hmac_sha256(secret, check));
        return encode_query(fields);
    }

    std::string escaped_value(const std::string_view value) {
        // Telegram sends JSON fields URL-encoded into initData; form_encode preserves JSON punctuation
        return mini_app::form_encode(value);
    }

    // ---------------------------------------------------------------- server helpers
    json::value ok_json(const json::value& result) {
        json::object object;
        object.set("ok", true).set("result", result);
        return std::move(object);
    }

    http_response ok_response(const json::value& result) {
        http_response response;
        response.status = 200;
        response.body = ok_json(result).dump();
        return response;
    }

    http_response api_error_response(const int code, const std::string& description,
        const json::object& parameters = {}) {
        json::object object;
        object.set("ok", false).set("error_code", code).set("description", description);
        if (!parameters.empty()) object.set("parameters", parameters);
        http_response response;
        response.status = 400;
        response.body = object.dump();
        return response;
    }

    json::object object_of(const std::string_view text) {
        return json::parse(text);
    }

    std::string update_message_json(const std::int64_t update_id, const std::int64_t message_id,
        const std::string_view text, const bool web_app = false) {
        json::object message;
        message.set("message_id", message_id).set("date", 1700000000);
        message.set("chat", json::object{{"id", 42}, {"type", "private"}, {"first_name", "Anna"}});
        message.set("from", json::object{{"id", 42}, {"is_bot", false}, {"first_name", "Anna"}});
        if (web_app) {
            message.set("web_app_data", json::object{{"data", "hello from mini app"}, {"button_text", "Open"}});
        } else if (!text.empty()) {
            message.set("text", std::string(text));
        }
        json::object update;
        update.set("update_id", update_id).set("message", std::move(message));
        return update.dump();
    }

    // ================================================================= 1. data model
    // Data model: JSON parsing of users/chats/messages/updates, to_json round-trips and parse_command
    void test_types() {
        const auto upd = update::from_json(json::parse_value(R"({
            "update_id": 100,
            "message": {
                "message_id": 7,
                "from": {"id": 5, "is_bot": false, "first_name": "Анна", "username": "anna", "language_code": "ru"},
                "chat": {"id": -100, "type": "supergroup", "title": "Клуб"},
                "date": 1700000000,
                "text": "hello world",
                "entities": [{"type": "bold", "offset": 0, "length": 5}],
                "reply_to_message": {"message_id": 6, "date": 1699999999, "chat": {"id": -100, "type": "supergroup"}},
                "photo": [{"file_id": "f1", "file_unique_id": "u1", "width": 90, "height": 60}]
            }
        })"));
        check(upd.update_id == 100, "update_id");
        check(upd.kind() == "message" && upd.message.has_value(), "update kind message");
        const auto& msg = *upd.message;
        check(msg.message_id == 7, "message_id");
        check(msg.from && msg.from->id == 5 && msg.from->first_name == "Анна" && msg.from->username == "anna",
            "from parsed");
        check(msg.from && msg.from->language_code == "ru", "language_code");
        check(msg.chat.id == -100 && msg.chat.type == chat_type::supergroup && msg.chat.title == "Клуб",
            "chat parsed");
        check(msg.text && *msg.text == "hello world", "text");
        check(msg.entities.size() == 1 && msg.entities[0].type == "bold" && msg.entities[0].length == 5,
            "entities");
        check(msg.reply_to_message && msg.reply_to_message->message_id == 6, "reply_to_message");
        check(msg.photo.size() == 1 && msg.photo[0].file_id == "f1" && msg.photo[0].width == 90, "photo");
        check(upd.raw.is_object() && upd.raw.contains("message"), "raw kept");

        const auto app_update = update::from_json(json::parse_value(
            update_message_json(101, 8, {}, true)));
        check(app_update.message && app_update.message->web_app_data, "web_app_data parsed");
        check(app_update.message->web_app_data && app_update.message->web_app_data->data == "hello from mini app" &&
              app_update.message->web_app_data->button_text == "Open", "web_app_data fields");

        const auto callback = update::from_json(json::parse_value(R"({
            "update_id": 102,
            "callback_query": {
                "id": "cb1",
                "from": {"id": 9, "is_bot": false, "first_name": "Bob"},
                "chat_instance": "ci",
                "data": "vote:yes",
                "message": {"message_id": 3, "date": 1, "chat": {"id": 9, "type": "private"}}
            }
        })"));
        check(callback.callback_query && callback.callback_query->id == "cb1" &&
              callback.callback_query->data == "vote:yes" && callback.callback_query->message.has_value(),
            "callback_query parsed");
        check(callback.kind() == "callback_query", "callback_query kind");

        const auto inline_update = update::from_json(json::parse_value(R"({
            "update_id": 103,
            "inline_query": {
                "id": "iq1",
                "from": {"id": 9, "is_bot": false, "first_name": "Bob"},
                "query": "cats",
                "offset": "20"
            }
        })"));
        check(inline_update.inline_query && inline_update.inline_query->query == "cats" &&
              inline_update.inline_query->offset == "20", "inline_query parsed");

        // Commands
        const auto cmd = parse_command("/START@My_Bot \"two words\" plain");
        check(cmd.is_command() && cmd.name == "start" && cmd.mention == "My_Bot", "command name and mention");
        check(cmd.args.size() == 2 && cmd.args[0] == "two words" && cmd.args[1] == "plain", "command args with quotes");
        check(!parse_command("hello").is_command(), "plain text is not a command");
        check(parse_command("/").name.empty(), "single slash is not a command");

        // RT: to_json of a user round-trips
        const auto reparsed = user::from_json(user::from_json(json::parse_value(
            R"({"id": 1, "is_bot": true, "first_name": "Bot", "username": "my_bot"})")).to_json());
        check(reparsed.id == 1 && reparsed.is_bot && reparsed.username == "my_bot", "user to_json round-trip");
    }

    // ================================================================= 2. keyboards
    // Inline/reply keyboards, WebApp buttons, menu buttons and markup_json
    void test_keyboards() {
        inline_keyboard_markup markup;
        markup.add_row({inline_keyboard_button::callback("Yes", "yes"), inline_keyboard_button::link("Site", "https://example.org")});
        markup.add_row({inline_keyboard_button::mini_app("Open App", "https://example.org/app")});
        const json::object inline_json = markup.to_json();
        const auto& rows = inline_json.at("inline_keyboard");
        check(rows.is_array() && rows.size() == 2, "inline keyboard rows");
        check(rows[0][0].get<std::string>("callback_data", "") == "yes", "inline callback_data");
        check(rows[0][1].get<std::string>("url", "") == "https://example.org", "inline url");
        check(rows[1][0].at_path("web_app.url").as_string() == "https://example.org/app", "inline web_app url");

        reply_keyboard_markup reply;
        reply.one_time_keyboard = true;
        reply.add_row({keyboard_button::mini_app("Launch", "https://example.org/app"), keyboard_button::text_button("Info")});
        reply.input_field_placeholder = "Choose";
        const auto reply_json = reply.to_json();
        check(reply_json.get<bool>("resize_keyboard", false) && reply_json.get<bool>("one_time_keyboard", false),
            "reply keyboard flags");
        check(reply_json.at("keyboard")[0][0].at_path("web_app.url").as_string() == "https://example.org/app",
            "reply keyboard web_app");
        check(reply_json.get<std::string>("input_field_placeholder", "") == "Choose", "placeholder");

        const auto remove_json = reply_keyboard_remove{}.to_json();
        check(remove_json.get<bool>("remove_keyboard", false), "remove_keyboard");

        const menu_button_web_app menu {"Open App", {"https://example.org/app"}};
        const auto menu_json = menu.to_json();
        check(menu_json.get<std::string>("type", "") == "web_app" &&
              menu_json.at_path("web_app.url").as_string() == "https://example.org/app" &&
              menu_json.get<std::string>("text", "") == "Open App", "menu_button_web_app");
        const auto markup_value = markup_json(reply);
        check(markup_value.is_object() && markup_value.contains("keyboard"), "markup_json");
    }

    // ================================================================= 3. Mini Apps initData
    // Mini App initData: form encoding, HMAC-SHA256 validation, age checks and Ed25519 signatures
    void test_mini_app() {
        // Form decoding, including Cyrillic and '+'
        const auto decoded = mini_app::form_decode("%D0%9F%D1%80%D0%B8%D0%B2%D0%B5%D1%82+%D0%BC%D0%B8%D1%80");
        check(decoded && *decoded == "Привет мир", "form_decode Cyrillic and plus");
        check(!mini_app::form_decode("%ZZ"), "form_decode bad escape");
        check(mini_app::form_encode("a b+я") == "a%20b%2B%D1%8F", "form_encode");

        const std::string token = "123456:TEST_TOKEN";
        const std::string user_json = R"({"id":42,"is_bot":false,"first_name":"Анна","last_name":"Петрова","username":"anna","language_code":"ru","is_premium":true})";
        const std::string chat_json = R"({"id":42,"type":"private","first_name":"Анна"})";

        std::map<std::string, std::string> fields;
        fields["query_id"] = "AAHdF6IQAAAAAN0XohDhrOrc";
        fields["user"] = user_json;
        fields["receiver"] = user_json;
        fields["chat"] = chat_json;
        fields["chat_type"] = "private";
        fields["chat_instance"] = "8428209589180549431";
        fields["start_param"] = "promo 42&x";
        fields["auth_date"] = "1700000000";
        fields["can_send_after"] = "30";
        const std::string raw = make_init_data(token, fields);

        mini_app::validation_options options;
        options.now_seconds = 1700000060;
        const auto result = mini_app::validate_init_data(raw, token, options);
        check(result.ok(), "valid initData accepted: " + result.message());
        check(result.data.user && result.data.user->id == 42 && result.data.user->first_name == "Анна" &&
              result.data.user->username == "anna" && result.data.user->is_premium, "user parsed from initData");
        check(result.data.chat && result.data.chat->id == 42 && result.data.chat->type == chat_type::private_chat,
            "chat parsed from initData");
        check(result.data.start_param && *result.data.start_param == "promo 42&x", "start_param decoded");
        check(result.data.query_id && *result.data.query_id == "AAHdF6IQAAAAAN0XohDhrOrc", "query_id");
        check(result.data.auth_date && *result.data.auth_date == 1700000000, "auth_date");
        check(result.data.can_send_after && *result.data.can_send_after == 30, "can_send_after");
        check(result.data.receiver && result.data.receiver->id == 42, "receiver parsed");

        // Tampering with any field invalidates the hash
        std::string tampered = raw;
        const auto pos = tampered.find("promo%2042");
        check(pos != std::string::npos, "start_param in raw");
        if (pos != std::string::npos) {
            tampered.replace(pos, 10, "hack%20424");
            check(mini_app::validate_init_data(tampered, token, options).error ==
                  mini_app::make_error_code(mini_app::errc::invalid_hash), "tampered initData rejected");
        }
        check(mini_app::validate_init_data(raw, "other:TOKEN", options).error ==
              mini_app::make_error_code(mini_app::errc::invalid_hash), "wrong bot token rejected");

        // Missing / malformed fields
        std::map<std::string, std::string> no_hash = fields;
        check(mini_app::validate_init_data(encode_query(no_hash), token, options).error ==
              mini_app::make_error_code(mini_app::errc::missing_hash), "missing hash");
        check(mini_app::validate_init_data("a=1&a=2&hash=00", token, options).error ==
              mini_app::make_error_code(mini_app::errc::malformed_query), "duplicate field");
        check(mini_app::validate_init_data("user=%ZZ", token, options).error ==
              mini_app::make_error_code(mini_app::errc::malformed_query), "malformed query");
        check(mini_app::validate_init_data(raw, "", options).error ==
              mini_app::make_error_code(mini_app::errc::empty_token), "empty token");

        // auth_date age and future
        options.now_seconds = 1700000000 + 90000;
        check(mini_app::validate_init_data(raw, token, options).error ==
              mini_app::make_error_code(mini_app::errc::expired), "expired initData");
        options.now_seconds = 1700000000 - 1000;
        check(mini_app::validate_init_data(raw, token, options).error ==
              mini_app::make_error_code(mini_app::errc::auth_date_in_future), "future auth_date");
        options.check_auth_date = false;
        check(mini_app::validate_init_data(raw, token, options).ok(), "auth_date check disabled");

        // Invalid user JSON
        options = {};
        options.now_seconds = 1700000060;
        std::map<std::string, std::string> bad_json = fields;
        bad_json["user"] = "{broken";
        const auto bad = mini_app::validate_init_data(make_init_data(token, bad_json), token, options);
        check(bad.error == mini_app::make_error_code(mini_app::errc::invalid_field_json), "invalid user JSON");

        // Third-party Ed25519 signature validation
        EVP_PKEY* pkey = nullptr;
        EVP_PKEY_CTX* key_context = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
        check(key_context != nullptr && EVP_PKEY_keygen_init(key_context) == 1, "Ed25519 keygen init");
        check(EVP_PKEY_keygen(key_context, &pkey) == 1, "Ed25519 keygen");
        EVP_PKEY_CTX_free(key_context);
        unsigned char public_key[32];
        std::size_t public_key_length = sizeof(public_key);
        check(pkey && EVP_PKEY_get_raw_public_key(pkey, public_key, &public_key_length) == 1 &&
              public_key_length == 32, "Ed25519 raw public key");

        std::map<std::string, std::string> signed_fields = fields;
        const std::string check_string = check_string_from(signed_fields);
        EVP_MD_CTX* md = EVP_MD_CTX_new();
        check(EVP_DigestSignInit(md, nullptr, nullptr, nullptr, pkey) == 1, "Ed25519 sign init");
        unsigned char signature[64];
        std::size_t signature_length = sizeof(signature);
        check(EVP_DigestSign(md, signature, &signature_length,
              reinterpret_cast<const unsigned char*>(check_string.data()), check_string.size()) == 1 &&
              signature_length == 64, "Ed25519 sign");
        EVP_MD_CTX_free(md);
        EVP_PKEY_free(pkey);

        signed_fields["signature"] = test_base64url(std::string_view(reinterpret_cast<const char*>(signature), 64));
        signed_fields["hash"] = "00";
        const std::string signed_raw = encode_query(signed_fields);
        const std::string public_key_hex = test_hex(std::string_view(reinterpret_cast<const char*>(public_key), 32));
        const auto verified = mini_app::verify_init_data_signature(signed_raw, public_key_hex, options);
        check(verified.ok(), "Ed25519 initData verified: " + verified.message());
        check(verified.data.user && verified.data.user->id == 42, "Ed25519 data parsed");

        std::map<std::string, std::string> tampered_signature = signed_fields;
        tampered_signature["signature"][0] = tampered_signature["signature"][0] == 'A' ? 'B' : 'A';
        check(mini_app::verify_init_data_signature(encode_query(tampered_signature), public_key_hex, options).error ==
              mini_app::make_error_code(mini_app::errc::invalid_signature), "Ed25519 tampered signature rejected");
        std::map<std::string, std::string> no_signature = signed_fields;
        no_signature.erase("signature");
        check(mini_app::verify_init_data_signature(encode_query(no_signature), public_key_hex, options).error ==
              mini_app::make_error_code(mini_app::errc::missing_signature), "Ed25519 missing signature");
        check(mini_app::verify_init_data_signature(signed_raw, "zz", options).error ==
              mini_app::make_error_code(mini_app::errc::invalid_signature), "Ed25519 bad public key");

        // Request helpers of the Mini App protocol
        http_request request;
        request.headers["x-telegram-init-data"] = raw;
        check(request.mini_app_init_data() == raw, "X-Telegram-Init-Data extraction");
        http_request auth_request;
        auth_request.headers["authorization"] = "tma " + raw;
        check(auth_request.mini_app_init_data() == raw, "Authorization: tma extraction");
    }

    // ================================================================= 4. HTTP client
    // HTTP client: GET/POST, keep-alive reuse, chunked bodies, headers and path prefixes
    void test_http_client() {
        fixture fx;
        auto server = http_server::create(fx.io().get_executor(), [] { http_server_options o; o.port = 0; return o; }());
        std::string last_body;
        std::string last_header;
        server->add_route("GET", "/hello", [](const http_request&, http_server::respond_cb respond) {
            http_response response;
            response.status = 200;
            response.content_type = "text/plain";
            response.body = "hello";
            respond(std::move(response));
        });
        server->add_route("POST", "/echo", [&](const http_request& request, http_server::respond_cb respond) {
            last_body = request.body;
            last_header = request.header("x-custom").value_or("");
            http_response response;
            response.status = 201;
            response.body = request.body;
            respond(std::move(response));
        });
        server->add_route("GET", "/no-content", [](const http_request&, http_server::respond_cb respond) {
            http_response response;
            response.status = 200;
            response.body.clear();
            respond(std::move(response));
        });

        server->async_start([&](const error_code& start_ec, const std::uint16_t port) {
            check(!start_ec && port != 0, "http server started on an ephemeral port");
            http_client_options options;
            options.base_url = "http://127.0.0.1:" + std::to_string(port);
            options.request_timeout = std::chrono::seconds(5);
            auto client = http_client::create(fx.io().get_executor(), options);
            check(!client->config_error(), "base url parsed");

            http_client_request get;
            get.method = "GET";
            get.path = "/hello";
            client->async_request(std::move(get), [&, client](const error_code& ec, const http_client_response& response) {
                check(!ec, "GET /hello no error");
                check(response.status == 200 && response.body == "hello", "GET /hello body");
                http_client_request post;
                post.method = "POST";
                post.path = "/echo";
                post.body = R"({"a":1})";
                post.headers["X-Custom"] = "value";
                client->async_request(std::move(post), [&, client](const error_code& ec2, const http_client_response& r2) {
                    check(!ec2, "POST /echo no error");
                    check(r2.status == 201 && r2.body == R"({"a":1})", "POST /echo echoed the body");
                    check(last_body == R"({"a":1})" && last_header == "value", "server got body and custom header");
                    http_client_request empty;
                    empty.method = "GET";
                    empty.path = "/no-content";
                    client->async_request(std::move(empty), [&, client](const error_code& ec3, const http_client_response& r3) {
                        check(!ec3 && r3.status == 200 && r3.body.empty(), "empty response body");
                        http_client_request missing;
                        missing.method = "GET";
                        missing.path = "/missing";
                        client->async_request(std::move(missing),
                            [&, client](const error_code& ec4, const http_client_response& r4) {
                                check(!ec4 && r4.status == 404, "404 is a response, not a transport error");
                                fx.finish();
                            });
                    });
                });
            });
        });
        fx.run();
    }

    // HTTP client error paths: invalid base URL, timeouts, concurrency and aborted requests
    void test_http_client_errors_and_timeout() {
        // Bad base URL
        {
            fixture fx;
            http_client_options options;
            options.base_url = "ftp://example.org";
            auto client = http_client::create(fx.io().get_executor(), options);
            check(client->config_error() == make_error_code(errc::invalid_base_url), "bad scheme rejected");
            client->async_request({}, [&](const error_code& ec, const http_client_response&) {
                check(ec == make_error_code(errc::invalid_base_url), "bad base url reported to callback");
                fx.finish();
            });
            fx.run();
        }
        // Prefix of base URL, timeout, two connections
        {
            fixture fx;
            auto server = http_server::create(fx.io().get_executor(), [] { http_server_options o; o.port = 0; return o; }());
            http_server::respond_cb saved_slow;
            server->add_route("POST", "/prefix/echo", [](const http_request& request, http_server::respond_cb respond) {
                http_response response;
                response.status = 200;
                response.body = request.path;
                respond(std::move(response));
            });
            server->add_route("GET", "/prefix/slow", [&](const http_request&, http_server::respond_cb respond) {
                saved_slow = std::move(respond);
                // Delayed through a timer: the connection stays busy for 250 ms
                auto timer = std::make_shared<asio::steady_timer>(fx.io());
                timer->expires_after(std::chrono::milliseconds(250));
                timer->async_wait([timer, saved = saved_slow](const error_code&) mutable {
                    http_response response;
                    response.status = 200;
                    response.body = "slow";
                    saved(std::move(response));
                });
            });
            server->add_route("GET", "/prefix/timeout", [](const http_request&, http_server::respond_cb) {
                // Never answers
            });
            server->add_route("GET", "/prefix/fast", [](const http_request&, http_server::respond_cb respond) {
                http_response response;
                response.status = 200;
                response.body = "fast";
                respond(std::move(response));
            });

            std::vector<std::string> order;
            bool slow_done = false;
            bool fast_done = false;
            auto finish_if_both = [&] {
                if (!slow_done || !fast_done) return;
                check(order.size() == 2 && order[0] == "fast" && order[1] == "slow",
                    "a second connection is used while the first is busy");
                fx.finish();
            };
            server->async_start([&](const error_code&, const std::uint16_t port) {
                http_client_options options;
                options.base_url = "http://127.0.0.1:" + std::to_string(port) + "/prefix/";
                options.max_connections = 2;
                auto client = http_client::create(fx.io().get_executor(), options);
                http_client_request echo;
                echo.method = "POST";
                echo.path = "/echo";
                client->async_request(std::move(echo), [&, client](const error_code& ec, const http_client_response& r) {
                    check(!ec && r.body == "/prefix/echo", "base path prefix applied");

                    // A timed out request
                    http_client_request timeout_request;
                    timeout_request.method = "GET";
                    timeout_request.path = "/timeout";
                    timeout_request.timeout = std::chrono::milliseconds(120);
                    client->async_request(std::move(timeout_request),
                        [&, client](const error_code& timeout_ec, const http_client_response&) {
                            check(timeout_ec == make_error_code(errc::request_timeout),
                                "request timeout reported");

                            // Two requests on two connections: the fast one overtakes the slow one
                            http_client_request slow;
                            slow.method = "GET";
                            slow.path = "/slow";
                            client->async_request(std::move(slow),
                                [&, client](const error_code& ec_slow, const http_client_response& r_slow) {
                                    check(!ec_slow && r_slow.body == "slow", "slow request succeeded");
                                    order.push_back("slow");
                                    slow_done = true;
                                    finish_if_both();
                                });
                            http_client_request fast;
                            fast.method = "GET";
                            fast.path = "/fast";
                            client->async_request(std::move(fast),
                                [&, client](const error_code& ec_fast, const http_client_response& r_fast) {
                                    check(!ec_fast && r_fast.body == "fast", "fast request succeeded");
                                    order.push_back("fast");
                                    fast_done = true;
                                    finish_if_both();
                                });
                        });
                });
            });
            fx.run();
        }
    }

    // Raw loopback server for responses that our http_server does not produce (chunked, EOF-delimited)
    void raw_exchange(fixture& fx, const std::string& response, const std::function<void(const error_code&, const http_client_response&)>& done) {
        auto acceptor = std::make_shared<tcp::acceptor>(fx.io(), tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
        const auto port = acceptor->local_endpoint().port();
        auto socket = std::make_shared<tcp::socket>(fx.io());
        acceptor->async_accept(*socket, [acceptor, socket, response, &fx](const error_code& ec) {
            if (ec) return;
            auto buffer = std::make_shared<std::array<char, 4096>>();
            auto response_ptr = std::make_shared<std::string>(response);
            socket->async_read_some(asio::buffer(*buffer), [buffer, socket, response_ptr](const error_code& read_ec, std::size_t) {
                if (read_ec) return;
                asio::async_write(*socket, asio::buffer(*response_ptr), [=](const error_code&, std::size_t) {
                    error_code ignored;
                    socket->shutdown(tcp::socket::shutdown_send, ignored);
                });
            });
        });
        http_client_options options;
        options.base_url = "http://127.0.0.1:" + std::to_string(port);
        options.request_timeout = std::chrono::seconds(5);
        auto client = http_client::create(fx.io().get_executor(), options);
        http_client_request request;
        request.method = "GET";
        request.path = "/raw";
        client->async_request(std::move(request), done);
    }

    // HTTP client against raw sockets: chunked with trailers, EOF-delimited bodies and bad chunks
    void test_http_client_raw_responses() {
        // A chunked body with extensions and a trailer
        {
            fixture fx;
            raw_exchange(fx,
                "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                "5\r\nhello\r\n6;ext=1\r\n world\r\n0\r\nX-Trailer: yes\r\n\r\n",
                [&](const error_code& ec, const http_client_response& response) {
                    check(!ec, "chunked response no error");
                    check(response.status == 200 && response.body == "hello world", "chunked body assembled");
                    fx.finish();
                });
            fx.run();
        }
        // A body terminated by EOF without Content-Length
        {
            fixture fx;
            raw_exchange(fx, "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nbody-until-eof",
                [&](const error_code& ec, const http_client_response& response) {
                    check(!ec, "EOF-delimited response no error");
                    check(response.body == "body-until-eof", "EOF-delimited body");
                    fx.finish();
                });
            fx.run();
        }
        // A malformed chunk size is an invalid_response
        {
            fixture fx;
            raw_exchange(fx, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n",
                [&](const error_code& ec, const http_client_response&) {
                    check(ec == make_error_code(errc::invalid_response), "malformed chunk rejected");
                    fx.finish();
                });
            fx.run();
        }
    }

    // ================================================================= 5. Bot API client
    // Bot API client: typed methods, error mapping, multipart upload and generic calls
    void test_api() {
        fixture fx;
        const std::string token = "123:TOKEN";
        auto server = http_server::create(fx.io().get_executor(), [] { http_server_options o; o.port = 0; return o; }());
        std::map<std::string, json::object> captured;
        std::string multipart_body;
        std::string multipart_content_type;
        int get_updates_calls = 0;
        int update_offset = -1;

        server->add_route("POST", "/bot" + token + "/getMe", [&](const http_request&, http_server::respond_cb respond) {
            respond(ok_response(json::parse_value(
                R"({"id":100,"is_bot":true,"first_name":"Test Bot","username":"test_bot"})")));
        });
        server->add_route("POST", "/bot" + token + "/sendMessage", [&](const http_request& request,
                            http_server::respond_cb respond) {
            const auto params = json::parse(request.body);
            captured["sendMessage"] = params;
            const auto text = params.get<std::string>("text", "");
            if (text == "fail") {
                respond(api_error_response(400, "Bad Request: chat not found", json::object{{"retry_after", 3}}));
                return;
            }
            json::object message;
            const auto& chat_value = params.at("chat_id");
            const std::int64_t answer_chat_id = chat_value.is_string() ? 42 : chat_value.as_int();
            message.set("message_id", 11).set("date", 1700000000)
                .set("chat", json::object{{"id", answer_chat_id}, {"type", "private"}})
                .set("text", text);
            respond(ok_response(message));
        });
        server->add_route("POST", "/bot" + token + "/errorHttp", [](const http_request&,
                            http_server::respond_cb respond) {
            http_response response;
            response.status = 502;
            response.content_type = "text/plain";
            response.body = "bad gateway";
            respond(std::move(response));
        });
        server->add_route("POST", "/bot" + token + "/invalidJson", [](const http_request&,
                            http_server::respond_cb respond) {
            http_response response;
            response.status = 200;
            response.body = "{not json";
            respond(std::move(response));
        });
        server->add_route("POST", "/bot" + token + "/getUpdates", [&](const http_request& request,
                            http_server::respond_cb respond) {
            ++get_updates_calls;
            const auto params = json::parse(request.body);
            update_offset = static_cast<int>(params.get<std::int64_t>("offset", 0));
            json::array updates;
            updates.push_back(json::parse_value(update_message_json(50, 1, "hello")));
            respond(ok_response(updates));
        });
        server->add_route("POST", "/bot" + token + "/answerWebAppQuery", [&](const http_request& request,
                            http_server::respond_cb respond) {
            captured["answerWebAppQuery"] = json::parse(request.body);
            respond(ok_response(json::object{{"inline_message_id", "inline-123"}}));
        });
        server->add_route("POST", "/bot" + token + "/sendPhoto", [&](const http_request& request,
                            http_server::respond_cb respond) {
            multipart_body = request.body;
            multipart_content_type = request.header("content-type").value_or("");
            json::object message;
            message.set("message_id", 12).set("date", 1700000000)
                .set("chat", json::object{{"id", 42}, {"type", "private"}})
                .set("caption", "photo caption");
            respond(ok_response(message));
        });

        server->async_start([&](const error_code&, const std::uint16_t port) {
            api_options options;
            options.base_url = "http://127.0.0.1:" + std::to_string(port);
            options.request_timeout = std::chrono::seconds(5);
            auto client = api::create(fx.io().get_executor(), token, options);

            client->get_me([&, client](const error& err, const user& me) {
                check(err.ok(), "getMe ok");
                check(me.id == 100 && me.is_bot && me.username == "test_bot", "getMe parsed");

                send_options send;
                send.parse_mode = parse_modes::html;
                send.reply_markup = json::value(reply_keyboard_remove {}.to_json());
                send.disable_notification = true;
                send.extra.set("link_preview_options", json::object{{"is_disabled", true}});
                client->send_message(42, "Hello <b>world</b>", send,
                    [&, client](const error& send_err, const message& msg) {
                        check(send_err.ok(), "sendMessage ok");
                        check(msg.message_id == 11 && msg.text && *msg.text == "Hello <b>world</b>", "message parsed");
                        const auto& params = captured["sendMessage"];
                        check((params.at("chat_id").is_number() || params.at("chat_id").is_u_number()) &&
                              params.at("chat_id").as_int() == 42, "numeric chat_id sent as number");
                        check(params.get<std::string>("parse_mode", "") == "HTML", "parse_mode sent");
                        check(params.at("reply_markup").contains("remove_keyboard"), "reply_markup sent");
                        check(params.contains("link_preview_options"), "extra parameter sent");

                        client->send_message(std::string("@channel"), "text", [&, client](
                            const error& err2, const message&) {
                            check(err2.ok(), "sendMessage with @channel ok");
                            check(captured["sendMessage"].get<std::string>("chat_id", "") == "@channel",
                                "string chat_id sent as string");

                            client->send_message(42, "fail", [&, client](const error& api_err, const message&) {
                                check(api_err.code == make_error_code(errc::api_error), "API error category");
                                check(api_err.api_code == 400, "API error code");
                                check(api_err.description == "Bad Request: chat not found", "API description");
                                check(api_err.retry_after() && *api_err.retry_after() == 3, "retry_after parameter");

                                client->async_call("errorHttp", {}, [&, client](const error& http_err,
                                                      const json::value&) {
                                    check(http_err.code == make_error_code(errc::http_error) &&
                                          http_err.api_code == 502, "HTTP 502 error with non-JSON body");

                                    client->async_call("invalidJson", {}, [&, client](const error& json_err,
                                                           const json::value&) {
                                        check(json_err.code == make_error_code(errc::invalid_response),
                                            "invalid JSON response reported");

                                        get_updates_options updates;
                                        updates.offset = 7;
                                        updates.limit = 10;
                                        updates.timeout_seconds = 0;
                                        updates.allowed_updates = {"message", "callback_query"};
                                        client->get_updates(updates, [&, client](const error& upd_err,
                                                               const std::vector<update>& list) {
                                            check(upd_err.ok(), "getUpdates ok");
                                            check(list.size() == 1 && list[0].update_id == 50 &&
                                                  list[0].message && list[0].message->text &&
                                                  *list[0].message->text == "hello", "updates parsed");
                                            check(get_updates_calls == 1 && update_offset == 7, "offset sent to server");

                                            client->answer_web_app_query("webapp-query-1",
                                                json::parse_value(R"({"type":"article","id":"1","title":"Result"})"),
                                                [&, client](const error& query_err, const std::string& inline_id) {
                                                    check(query_err.ok() && inline_id == "inline-123",
                                                        "answerWebAppQuery result");
                                                    const auto& params = captured["answerWebAppQuery"];
                                                    check(params.get<std::string>("web_app_query_id", "") ==
                                                          "webapp-query-1", "answerWebAppQuery parameter");
                                                    check(params.at("result").get<std::string>("type", "") ==
                                                          "article", "answerWebAppQuery result sent");

                                                    client->send_photo_upload(42, "cat.png",
                                                        std::string("\x89PNG\r\n\x1a\nDATA", 12), "photo caption", {},
                                                        [&, client](const error& upload_err, const message& uploaded) {
                                                            check(upload_err.ok(), "sendPhoto upload ok");
                                                            check(uploaded.message_id == 12 && uploaded.caption &&
                                                                  *uploaded.caption == "photo caption",
                                                                "upload response parsed");
                                                            check(multipart_content_type.find(
                                                                      "multipart/form-data; boundary=") == 0,
                                                                "multipart content type");
                                                            check(multipart_body.find("name=\"photo\"; filename=\"cat.png\"") !=
                                                                  std::string::npos, "multipart file headers");
                                                            check(multipart_body.find("\x89PNG") != std::string::npos &&
                                                                  multipart_body.find("photo caption") !=
                                                                      std::string::npos, "multipart file and caption");
                                                            fx.finish();
                                                        });
                                                });
                                        });
                                    });
                                });
                            });
                        });
                    });
            });
        });
        fx.run();
    }

    // ================================================================= 6. bot dispatcher, polling and webhook
    // Bot dispatcher: commands, text, callbacks, inline, web_app_data, middleware and handler exceptions
    void test_bot_dispatcher() {
        fixture fx;
        const std::string token = "123:TOKEN";
        auto server = http_server::create(fx.io().get_executor(), [] { http_server_options o; o.port = 0; return o; }());
        int answer_calls = 0;
        std::string answer_text;
        std::string inline_results;

        server->add_route("POST", "/bot" + token + "/answerCallbackQuery",
            [&](const http_request& request, http_server::respond_cb respond) {
                ++answer_calls;
                answer_text = json::parse(request.body).get<std::string>("text", "");
                respond(ok_response(true));
            });
        server->add_route("POST", "/bot" + token + "/answerInlineQuery",
            [&](const http_request& request, http_server::respond_cb respond) {
                inline_results = json::parse(request.body).at("results").dump();
                respond(ok_response(true));
            });

        int start_calls = 0;
        int text_calls = 0;
        int message_calls = 0;
        int web_app_calls = 0;
        int callback_calls = 0;
        int inline_calls = 0;
        int update_calls = 0;
        std::vector<std::string> args_seen;
        std::string handler_error;
        auto dispatch_next = std::make_shared<std::function<void()>>();
        auto update_index = std::make_shared<int>(0);
        const auto other_bot_command = update::from_json(json::parse_value(
            update_message_json(7, 5, "/start@Other_Bot")));
        std::vector<update> updates;
        updates.push_back(update::from_json(json::parse_value(
            update_message_json(1, 1, "/start@My_Bot \"two words\" plain"))));
        updates.push_back(update::from_json(json::parse_value(update_message_json(2, 2, "hello"))));
        updates.push_back(update::from_json(json::parse_value(update_message_json(3, 3, {}, true))));
        updates.push_back(update::from_json(json::parse_value(R"({
            "update_id": 4,
            "callback_query": {"id": "cb", "from": {"id": 1, "is_bot": false, "first_name": "A"}, "data": "x"}
        })")));
        updates.push_back(update::from_json(json::parse_value(R"({
            "update_id": 5,
            "inline_query": {"id": "iq", "from": {"id": 1, "is_bot": false, "first_name": "A"}, "query": "cats", "offset": ""}
        })")));
        updates.push_back(update::from_json(json::parse_value(update_message_json(6, 4, ""))));
        std::shared_ptr<bot> my_bot;

        server->async_start([&](const error_code&, const std::uint16_t port) {
            api_options options;
            options.base_url = "http://127.0.0.1:" + std::to_string(port);
            auto client = api::create(fx.io().get_executor(), token, options);
            my_bot = bot::create(fx.io().get_executor(), client);
            my_bot->set_username("My_Bot");

            my_bot->on_update([&](const update&, api&) { ++update_calls; });
            my_bot->on_command("start", [&](const message_context& ctx, const std::vector<std::string>& args) {
                ++start_calls;
                args_seen = args;
                check(ctx.msg.chat.id == 42 && ctx.tg != nullptr, "command context");
            });
            my_bot->on_text([&](const message_context& ctx) {
                ++text_calls;
                check(ctx.msg.text.has_value(), "text context");
            });
            my_bot->on_message([&](const message_context&) { ++message_calls; });
            my_bot->on_web_app_data([&](const web_app_context& ctx) {
                ++web_app_calls;
                check(ctx.data.data == "hello from mini app" && ctx.data.button_text == "Open", "web_app context");
            });
            my_bot->on_callback_query([&](const callback_context& ctx) {
                ++callback_calls;
                ctx.answer("Done", true, [&](const error& err, bool ok) {
                    check(err.ok() && ok, "answerCallbackQuery callback");
                });
            });
            my_bot->on_inline_query([&](const inline_context& ctx) {
                ++inline_calls;
                json::array results;
                results.push_back(json::object{{"type", "article"}, {"id", "1"}, {"title", ctx.query.query}});
                ctx.answer(std::move(results));
            });
            my_bot->on_handler_error([&](const std::string& message) { handler_error = message; });

            *dispatch_next = [&] {
                if (*update_index >= static_cast<int>(updates.size())) {
                    check(update_calls == 6, "on_update called for every update");
                    check(start_calls == 1 && args_seen.size() == 2 && args_seen[0] == "two words" &&
                          args_seen[1] == "plain", "command handler and arguments");
                    check(text_calls == 1, "on_text for a plain text message");
                    check(web_app_calls == 1, "web_app_data handler");
                    check(callback_calls == 1, "callback handler called");
                    check(inline_calls == 1, "inline handler called");
                    check(message_calls == 1, "on_message fallback for a message without text");
                    my_bot->async_dispatch(other_bot_command, [&] {
                        check(start_calls == 1 && text_calls == 1, "command of another bot is ignored, not sent to on_text");
                        // A handler that throws is reported and does not stop the dispatcher
                        my_bot->on_text([&](const message_context&) { throw std::runtime_error("boom"); });
                        my_bot->async_dispatch(update::from_json(json::parse_value(
                            update_message_json(7, 2, "trigger"))), [&] {
                            check(handler_error == "on_text: boom", "handler exception reported");
                            wait_until(fx.io(), [&] {
                                return answer_calls == 1 && !inline_results.empty();
                            }, std::chrono::milliseconds(2000), [&](const bool completed) {
                                check(completed, "answers reached the mock API");
                                check(answer_calls == 1 && answer_text == "Done", "callback answer sent to API");
                                check(inline_results.find("cats") != std::string::npos, "inline answer sent to API");
                                fx.finish();
                            });
                        });
                    });
                    return;
                }
                my_bot->async_dispatch(updates[*update_index], [&] {
                    ++*update_index;
                    (*dispatch_next)();
                });
            };
            (*dispatch_next)();
        });
        fx.run();
    }

    // Long polling loop: getUpdates offset, processing and stop_polling()
    void test_bot_polling() {
        fixture fx;
        const std::string token = "123:TOKEN";
        auto server = http_server::create(fx.io().get_executor(), [] { http_server_options o; o.port = 0; return o; }());
        int get_updates_calls = 0;
        std::vector<std::int64_t> offsets;

        server->add_route("POST", "/bot" + token + "/getUpdates",
            [&](const http_request& request, http_server::respond_cb respond) {
                ++get_updates_calls;
                const auto params = json::parse(request.body);
                offsets.push_back(params.get<std::int64_t>("offset", -1));
                json::array updates;
                if (get_updates_calls == 1) {
                    updates.push_back(json::parse_value(update_message_json(5, 1, "one")));
                    updates.push_back(json::parse_value(update_message_json(9, 2, "/stop")));
                }
                respond(ok_response(updates));
            });

        std::vector<int> handled;
        polling_options polling;
        polling.updates.timeout_seconds = 0;
        polling.retry_min = std::chrono::milliseconds(50);
        polling.retry_max = std::chrono::milliseconds(100);
        std::shared_ptr<bot> my_bot;
        server->async_start([&](const error_code&, const std::uint16_t port) {
            api_options options;
            options.base_url = "http://127.0.0.1:" + std::to_string(port);
            auto client = api::create(fx.io().get_executor(), token, options);
            my_bot = bot::create(fx.io().get_executor(), client);
            my_bot->on_text([&](const message_context& ctx) {
                handled.push_back(static_cast<int>(ctx.msg.message_id));
            });
            my_bot->on_command("stop", [&](const message_context&, const std::vector<std::string>&) {
                handled.push_back(2);
                my_bot->stop_polling();
            });
            my_bot->start_polling(polling);

            wait_until(fx.io(), [&] { return !my_bot->polling() && handled.size() == 2; },
                std::chrono::milliseconds(2000), [&](const bool completed) {
                    check(completed, "polling stopped inside the handler");
                    // Give a buggy loop time to issue an extra request before checking the count
                    auto timer = std::make_shared<asio::steady_timer>(fx.io());
                    timer->expires_after(std::chrono::milliseconds(100));
                    timer->async_wait([&, timer](const error_code&) {
                        check(!my_bot->polling(), "stop_polling inside a handler stops the loop");
                        check(get_updates_calls == 1, "no getUpdates after stop");
                        check(offsets.size() == 1 && offsets[0] == 0, "first getUpdates without an offset");
                        check(my_bot->offset() == 10, "offset advanced to the last update_id + 1");
                        check(handled.size() == 2 && handled[0] == 1 && handled[1] == 2,
                            "updates dispatched in order");
                        fx.finish();
                    });
                });
        });
        fx.run();
    }

    // Long polling stops on a fatal 401 error and reports it to on_polling_error
    void test_bot_polling_unauthorized() {
        fixture fx;
        const std::string token = "123:BAD";
        auto server = http_server::create(fx.io().get_executor(), [] { http_server_options o; o.port = 0; return o; }());
        int calls = 0;
        server->add_route("POST", "/bot" + token + "/getUpdates", [&](const http_request&,
                            http_server::respond_cb respond) {
            ++calls;
            respond(api_error_response(401, "Unauthorized"));
        });
        int polling_errors = 0;
        int last_api_code = 0;
        polling_options polling;
        polling.updates.timeout_seconds = 0;
        std::shared_ptr<bot> my_bot;
        server->async_start([&](const error_code&, const std::uint16_t port) {
            api_options options;
            options.base_url = "http://127.0.0.1:" + std::to_string(port);
            my_bot = bot::create(fx.io().get_executor(), token, options);
            my_bot->on_polling_error([&](const error& err) {
                ++polling_errors;
                last_api_code = err.api_code;
            });
            my_bot->start_polling(polling);
            wait_until(fx.io(), [&] { return polling_errors >= 1 && !my_bot->polling(); },
                std::chrono::milliseconds(2000), [&](const bool completed) {
                    check(completed, "polling stopped after 401");
                    auto timer = std::make_shared<asio::steady_timer>(fx.io());
                    timer->expires_after(std::chrono::milliseconds(80));
                    timer->async_wait([&, timer](const error_code&) {
                        check(polling_errors == 1 && last_api_code == 401, "polling error reported");
                        check(calls == 1 && !my_bot->polling(), "401 stops polling instead of retrying");
                        fx.finish();
                    });
                });
        });
        fx.run();
    }

    // Webhook route: secret token, update validation, and static file serving with traversal protection
    void test_webhook_and_static() {
        fixture fx;
        auto server = http_server::create(fx.io().get_executor(), [] { http_server_options o; o.port = 0; return o; }());
        const std::string token = "123:TOKEN";
        auto my_bot = bot::create(fx.io().get_executor(), token);
        int commands = 0;
        my_bot->on_command("ping", [&](const message_context&, const std::vector<std::string>&) { ++commands; });
        my_bot->attach_webhook(*server, "/webhook", "secret-token");

        const auto temp = std::filesystem::temp_directory_path() /
            ("ashprenger_telegram_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(temp);
        std::ofstream(temp / "index.html") << "<h1>Mini App</h1>";
        std::ofstream(temp / "app.js") << "console.log('hi');";
        server->serve_static("/app", temp);

        server->async_start([&](const error_code&, const std::uint16_t port) {
            http_client_options options;
            options.base_url = "http://127.0.0.1:" + std::to_string(port);
            options.request_timeout = std::chrono::seconds(5);
            auto client = http_client::create(fx.io().get_executor(), options);

            auto post_update = [&, client](std::string body, std::string secret, auto&& done) {
                http_client_request request;
                request.method = "POST";
                request.path = "/webhook";
                request.body = std::move(body);
                if (!secret.empty()) request.headers["X-Telegram-Bot-Api-Secret-Token"] = std::move(secret);
                client->async_request(std::move(request), done);
            };

            post_update(update_message_json(1, 1, "/ping"), "secret-token",
                [&, client, post_update](const error_code& ec, const http_client_response& response) {
                    check(!ec && response.status == 200, "webhook update accepted");
                    post_update(update_message_json(2, 2, "/ping"), "wrong",
                        [&, client, post_update](const error_code& ec2, const http_client_response& response2) {
                            check(!ec2 && response2.status == 401, "webhook secret token checked");
                            post_update("{broken json", "secret-token",
                                [&, client](const error_code& ec3, const http_client_response& response3) {
                                    check(!ec3 && response3.status == 400, "invalid update body rejected");

                                    http_client_request static_request;
                                    static_request.method = "GET";
                                    static_request.path = "/app/";
                                    client->async_request(std::move(static_request),
                                        [&, client](const error_code& ec4, const http_client_response& r4) {
                                            check(!ec4 && r4.status == 200 &&
                                                  r4.body.find("Mini App") != std::string::npos,
                                                "static index served");

                                            http_client_request script;
                                            script.method = "GET";
                                            script.path = "/app/app.js";
                                            client->async_request(std::move(script),
                                                [&, client](const error_code& ec5, const http_client_response& r5) {
                                                    check(!ec5 && r5.status == 200 &&
                                                          r5.body.find("console.log") != std::string::npos,
                                                        "static script served");

                                                    http_client_request traversal;
                                                    traversal.method = "GET";
                                                    traversal.path = "/app/%2e%2e/escaped";
                                                    client->async_request(std::move(traversal),
                                                        [&, client](const error_code& ec6,
                                                            const http_client_response& r6) {
                                                            check(!ec6 && (r6.status == 403 || r6.status == 404),
                                                                "path traversal rejected");

                                                            wait_until(fx.io(), [&] { return commands >= 1; },
                                                                std::chrono::milliseconds(2000),
                                                                [&](const bool completed) {
                                                                    check(completed, "webhook update dispatched");
                                                                    auto timer = std::make_shared<asio::steady_timer>(fx.io());
                                                                    timer->expires_after(std::chrono::milliseconds(60));
                                                                    timer->async_wait([&, timer](const error_code&) {
                                                                        check(commands == 1,
                                                                            "only the authorized valid update was dispatched");
                                                                        fx.finish();
                                                                    });
                                                                });
                                                        });
                                                });
                                        });
                                });
                        });
                });
        });
        fx.run();
        std::error_code ignored;
        std::filesystem::remove_all(temp, ignored);
    }

    // Request validation, callback exception safety and shutdown lifecycle of http_client
    void test_http_client_validation_and_shutdown() {
        fixture fx;
        http_client_options options;
        options.base_url = "http://127.0.0.1:1";
        auto client = http_client::create(fx.io().get_executor(), options);
        http_client_request bad;
        bad.method = "POST";
        bad.path = "/x";
        bad.headers["X-Test"] = "value\r\nInjected: 1";
        client->async_request(std::move(bad), [&, client](const error_code& ec, const http_client_response&) {
            check(ec == make_error_code(errc::invalid_request), "header with CRLF rejected");
            http_client_request bad_path;
            bad_path.method = "POST";
            bad_path.path = "/bad path";
            client->async_request(std::move(bad_path), [&, client](const error_code& ec2, const http_client_response&) {
                check(ec2 == make_error_code(errc::invalid_request), "path with space rejected");
                client->shutdown();
                http_client_request after;
                after.path = "/after";
                client->async_request(std::move(after), [&](const error_code& ec3, const http_client_response&) {
                    check(ec3 == make_error_code(asio::error::operation_aborted),
                        "request after shutdown rejected with operation_aborted");

                    http_client_options spaced;
                    spaced.base_url = "http://example.org/bad path";
                    check(http_client::create(fx.io().get_executor(), spaced)->config_error() ==
                              make_error_code(errc::invalid_base_url),
                        "base_url with space rejected");
                    auto throwing = http_client::create(fx.io().get_executor(), spaced);
                    throwing->async_request({}, [](const error_code&, const http_client_response&) {
                        throw std::runtime_error("callback exception");
                    });
                    throwing->async_request({}, [&](const error_code& ec4, const http_client_response&) {
                        check(ec4 == make_error_code(errc::invalid_base_url), "callback exception swallowed");
                        fx.finish();
                    });
                });
            });
        });
        fx.run();
    }

    // http_request helpers
    // http_request helpers: headers (case-insensitive), query parameters and Mini App initData extraction
    void test_http_request_helpers() {
        http_request request;
        request.query = "user=%D0%90%D0%BD%D0%BD%D0%B0&start_param=hi+there&flag";
        check(request.query_param("user") && *request.query_param("user") == "Анна", "query_param decoded");
        check(request.query_param("start_param") && *request.query_param("start_param") == "hi there",
            "query_param plus");
        check(request.query_param("missing") == std::nullopt, "query_param missing");
    }

} // namespace

int main() {
    test_types();
    test_keyboards();
    test_mini_app();
    test_http_request_helpers();
    test_http_client();
    test_http_client_errors_and_timeout();
    test_http_client_raw_responses();
    test_http_client_validation_and_shutdown();
    test_api();
    test_bot_dispatcher();
    test_bot_polling();
    test_bot_polling_unauthorized();
    test_webhook_and_static();

    if (failures == 0) std::cout << "all telegram tests passed\n";
    else std::cout << failures << " telegram test(s) failed\n";
    return failures == 0 ? 0 : 1;
}
