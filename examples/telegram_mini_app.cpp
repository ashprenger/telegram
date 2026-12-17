// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Telegram Mini App backend on ashprenger::telegram:
//   * serves the static frontend from telegram/mini_app (index.html, app.js, styles.css),
//   * validates WebApp initData of every API request with the bot token (HMAC-SHA256, constant-time),
//   * exposes /api/me, /api/feedback (POST/GET),
//   * runs the bot that opens the Mini App with an inline button, a reply keyboard button and the menu button.
//
// Run:
//   TELEGRAM_BOT_TOKEN=123456:ABC... MINI_APP_URL=https://app.example.org ./example_telegram_mini_app
// Offline self-test (serves the files on the loopback, signs initData itself, checks every endpoint):
//   ./example_telegram_mini_app --demo

#include <ashprenger/telegram.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <openssl/evp.h>
#include <openssl/hmac.h>

#ifndef ASHPRENGER_TELEGRAM_MINI_APP_DIR
#define ASHPRENGER_TELEGRAM_MINI_APP_DIR "telegram/mini_app"
#endif

namespace asio = boost::asio;
using namespace ashprenger::telegram;

namespace {
    namespace json = ashprenger::json;
    std::string env_or(const char* name, const std::string& fallback = {}) {
        if (const char* value = std::getenv(name); value && *value) return value;
        return fallback;
    }

    struct feedback_item {
        std::string author;
        int rating {0};
        std::string text;
    };

    struct app_state {
        std::string token;
        std::vector<feedback_item> feedback;
    };

    void register_api_routes(http_server& server, const std::shared_ptr<app_state>& state) {
        // mini_app::with_user validates X-Telegram-Init-Data / Authorization: tma and answers 401 on failure
        server.add_route("GET", "/api/me", mini_app::with_user(state->token,
            [](const http_request&, const mini_app::init_data& data, http_server::respond_cb respond) {
                json::object body;
                body.set("ok", true).set("user", data.user->to_json());
                body.set("start_param", data.start_param.value_or(""));
                body.set("query_id", data.query_id.value_or(""));
                body.set("chat_instance", data.chat_instance.value_or(""));
                body.set("auth_date", data.auth_date.value_or(0));
                if (data.chat) body.set("chat", data.chat->to_json());
                respond(http_response::json(200, body));
            }));

        server.add_route("POST", "/api/feedback", mini_app::with_user(state->token,
            [state](const http_request& request, const mini_app::init_data& data,
                http_server::respond_cb respond) {
                json::value document;
                try {
                    document = json::parse_value(request.body);
                } catch (const std::exception& exception) {
                    respond(mini_app::unauthorized(400, std::string("Invalid JSON: ") + exception.what()));
                    return;
                }
                if (!document.is_object()) {
                    respond(mini_app::unauthorized(400, "The body must be a JSON object"));
                    return;
                }
                std::string text;
                if (const auto* text_value = document.find("text"); text_value && text_value->is_string())
                    text = text_value->as_string();
                while (!text.empty() && (text.front() == ' ' || text.front() == '\n' || text.front() == '\t'))
                    text.erase(text.begin());
                while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\t'))
                    text.pop_back();
                if (text.empty() || text.size() > 500) {
                    respond(mini_app::unauthorized(400, "text must be 1..500 characters"));
                    return;
                }
                int rating = 0;
                if (const auto* rating_value = document.find("rating");
                    rating_value && (rating_value->is_number() || rating_value->is_u_number())) {
                    rating = static_cast<int>(rating_value->as_int());
                }
                if (rating < 1 || rating > 5) {
                    respond(mini_app::unauthorized(400, "rating must be 1..5"));
                    return;
                }
                feedback_item item;
                item.author = data.user->first_name;
                if (data.user->username) item.author += " (@" + *data.user->username + ")";
                item.rating = rating;
                item.text = std::move(text);
                state->feedback.push_back(std::move(item));
                json::object answer;
                answer.set("ok", true).set("count", state->feedback.size());
                respond(http_response::json(200, answer));
            }));

        server.add_route("GET", "/api/feedback", mini_app::with_user(state->token,
            [state](const http_request&, const mini_app::init_data&, http_server::respond_cb respond) {
                json::array items;
                const std::size_t total = state->feedback.size();
                const std::size_t from = total > 20 ? total - 20 : 0;
                for (std::size_t i = total; i > from; --i) {
                    const auto& item = state->feedback[i - 1];
                    json::object entry;
                    entry.set("author", item.author).set("rating", item.rating).set("text", item.text);
                    items.push_back(std::move(entry));
                }
                json::object answer;
                answer.set("ok", true).set("items", std::move(items));
                respond(http_response::json(200, answer));
            }));
    }

    void setup_mini_app_bot(const std::shared_ptr<bot>& my_bot, std::string mini_app_url) {
        my_bot->on_command("start", [mini_app_url](const message_context& ctx,
                                           const std::vector<std::string>&) {
            inline_keyboard_markup keyboard;
            keyboard.add_row({inline_keyboard_button::mini_app("🚀 Открыть Mini App", mini_app_url)});
            keyboard.add_row({inline_keyboard_button::callback("ℹ️ Что умеет", "about")});
            send_options options;
            options.parse_mode = parse_modes::html;
            options.reply_markup = markup_json(keyboard);
            ctx.reply("Привет, <b>" + (ctx.msg.from ? ctx.msg.from->first_name : "друг") +
                      "</b>!\nОткрой Mini App кнопкой ниже — сервер проверит подпись <code>initData</code> ключом бота.",
                std::move(options));
        });

        my_bot->on_command("open", [mini_app_url](const message_context& ctx,
                                        const std::vector<std::string>&) {
            ctx.send_mini_app_button(
                "Нажми кнопку внизу. Данные из Mini App (sendData) вернутся боту сообщением web_app_data.",
                "🚀 Открыть Mini App", mini_app_url, true);
        });

        my_bot->on_callback_query([](const callback_context& ctx) {
            ctx.answer("Mini App проверяет initData через HMAC-SHA256(key=\"WebAppData\", data=bot_token).", true);
        });

        my_bot->on_web_app_data([](const web_app_context& ctx) {
            ctx.reply("Mini App прислал данные: " + ctx.data.data);
        });

        my_bot->on_text([](const message_context& ctx) {
            ctx.reply("Открой Mini App командой /start или /open, или напиши /help.");
        });

        my_bot->on_polling_error([](const error& err) { std::cerr << "polling error: " << err.message() << '\n'; });
        my_bot->on_handler_error([](const std::string& message) { std::cerr << "handler error: " << message << '\n'; });
    }

    // ---------------------------------------------------------------- demo helpers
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

    std::string make_demo_init_data(const std::string& token) {
        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        std::map<std::string, std::string> fields;
        fields["auth_date"] = std::to_string(now);
        fields["query_id"] = "AAHdF6IQAAAAAN0XohDhrOrc";
        fields["start_param"] = "promo";
        fields["chat_type"] = "private";
        fields["chat_instance"] = "8428209589180549431";
        fields["user"] = R"({"id":42,"is_bot":false,"first_name":"Анна","last_name":"Петрова","username":"anna","language_code":"ru"})";

        std::string check_string;
        for (const auto& [key, value] : fields) {
            if (!check_string.empty()) check_string.push_back('\n');
            check_string.append(key).push_back('=');
            check_string.append(value);
        }
        const std::string secret = test_hmac_sha256("WebAppData", token);
        fields["hash"] = test_hex(test_hmac_sha256(secret, check_string));

        std::string query;
        for (const auto& [key, value] : fields) {
            if (!query.empty()) query.push_back('&');
            query.append(mini_app::form_encode(key)).push_back('=');
            query.append(mini_app::form_encode(value));
        }
        return query;
    }

    int run_demo(const std::string& assets_dir) {
        auto failures = std::make_shared<int>(0);
        auto check = [failures](const bool condition, const std::string& name) {
            if (!condition) {
                ++*failures;
                std::cout << "FAIL  " << name << '\n';
            }
        };

        asio::io_context io;
        auto state = std::make_shared<app_state>();
        state->token = "123:DEMO_TOKEN";
        http_server_options demo_server_options;
        demo_server_options.port = 0;
        auto server = http_server::create(io.get_executor(), demo_server_options);
        register_api_routes(*server, state);
        mini_app::serve(*server, "/", assets_dir);

        const std::string raw_init_data = make_demo_init_data(state->token);
        const std::string tampered = raw_init_data + "&extra=1";

        auto finish = [&] {
            const bool ok = *failures == 0;
            std::cout << (ok ? "example_telegram_mini_app demo ok\n" : "demo FAILED\n");
            io.stop();
        };

        server->async_start([&, check, finish, raw_init_data, tampered](const boost::system::error_code& start_ec,
                                 const std::uint16_t port) {
            check(!start_ec && port != 0, "server started");
            http_client_options options;
            options.base_url = "http://127.0.0.1:" + std::to_string(port);
            options.request_timeout = std::chrono::seconds(5);
            auto client = http_client::create(io.get_executor(), options);

            auto request = std::make_shared<std::function<void(std::string, std::string, std::string, std::string,
                std::function<void(const boost::system::error_code&, const http_client_response&)>)>>();
            *request = [client](std::string method, std::string path, std::string init_data, std::string body,
                            std::function<void(const boost::system::error_code&, const http_client_response&)> done) {
                http_client_request req;
                req.method = std::move(method);
                req.path = std::move(path);
                req.body = std::move(body);
                if (!init_data.empty()) req.headers["X-Telegram-Init-Data"] = std::move(init_data);
                if (!req.body.empty()) req.content_type = "application/json";
                client->async_request(std::move(req), std::move(done));
            };

            (*request)("GET", "/", "", "", [check, request, finish, raw_init_data, tampered](
                        const boost::system::error_code& ec, const http_client_response& response) {
                check(!ec && response.status == 200 &&
                      response.body.find("Демо-приложение") != std::string::npos, "index.html served");
                (*request)("GET", "/styles.css", "", "", [check, request, finish, raw_init_data, tampered](
                            const boost::system::error_code& css_ec, const http_client_response& css) {
                    check(!css_ec && css.status == 200 && css.body.find("--tg-bg") != std::string::npos,
                        "styles.css served");
                    (*request)("GET", "/app.js", "", "", [check, request, finish, raw_init_data, tampered](
                                const boost::system::error_code& js_ec, const http_client_response& js) {
                        check(!js_ec && js.status == 200 && js.body.find("initData") != std::string::npos,
                            "app.js served");
                        (*request)("GET", "/api/me", "", "", [check, request, finish, raw_init_data, tampered](
                                    const boost::system::error_code& noauth_ec, const http_client_response& noauth) {
                            check(!noauth_ec && noauth.status == 401, "API rejects a request without initData");
                            (*request)("GET", "/api/me", raw_init_data, "", [check, request, finish, raw_init_data, tampered](
                                        const boost::system::error_code& me_ec, const http_client_response& me) {
                                check(!me_ec && me.status == 200, "API accepts valid initData");
                                try {
                                    const auto doc = json::parse(me.body);
                                    const auto* user = doc.find_value("user");
                                    check(user && user->is_object() && user->get<std::int64_t>("id", 0) == 42 &&
                                          user->get<std::string>("first_name", "") == "Анна" &&
                                          doc.get<std::string>("start_param", "") == "promo",
                                        "user and start_param parsed from initData");
                                } catch (const std::exception& exception) {
                                    check(false, std::string("API /api/me response: ") + exception.what());
                                }
                                (*request)("POST", "/api/feedback", raw_init_data,
                                    R"({"text":"Отличный Mini App","rating":5})",
                                    [check, request, finish, raw_init_data, tampered](
                                        const boost::system::error_code& post_ec,
                                        const http_client_response& post) {
                                        check(!post_ec && post.status == 200 && post.body.find("\"count\":1") != std::string::npos,
                                            "feedback accepted and stored");
                                        (*request)("POST", "/api/feedback", tampered,
                                            R"({"text":"hack","rating":1})",
                                            [check, request, finish, raw_init_data, tampered](
                                                const boost::system::error_code& bad_ec,
                                                const http_client_response& bad) {
                                                check(!bad_ec && bad.status == 401,
                                                    "tampered initData rejected");
                                                (*request)("GET", "/api/feedback", raw_init_data, "",
                                                    [check, request, finish, raw_init_data, tampered](const boost::system::error_code& list_ec,
                                                        const http_client_response& list) {
                                                        check(!list_ec && list.status == 200 &&
                                                              list.body.find("Отличный Mini App") != std::string::npos &&
                                                              list.body.find("Анна") != std::string::npos,
                                                            "feedback list returned");
                                                        finish();
                                                    });
                                            });
                                    });
                            });
                        });
                    });
                });
            });
        });
        io.run();
        return *failures == 0 ? 0 : 1;
    }

} // namespace

int main(int argc, char** argv) {
    bool demo = false;
    std::string token = env_or("TELEGRAM_BOT_TOKEN");
    std::string host = env_or("HOST", "127.0.0.1");
    std::string port_text = env_or("PORT", "8080");
    std::string assets = ASHPRENGER_TELEGRAM_MINI_APP_DIR;
    std::string mini_app_url = env_or("MINI_APP_URL");

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--demo") demo = true;
        else if (arg == "--token" && i + 1 < argc) token = argv[++i];
        else if (arg == "--host" && i + 1 < argc) host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) port_text = argv[++i];
        else if (arg == "--assets" && i + 1 < argc) assets = argv[++i];
        else if (arg == "--mini-app-url" && i + 1 < argc) mini_app_url = argv[++i];
        else if (arg == "--help") {
            std::cout << "usage: " << argv[0] << " [--token TOKEN] [--host HOST] [--port PORT]"
                      << " [--assets DIR] [--mini-app-url URL] [--demo]\n";
            return 0;
        }
    }

    if (!std::filesystem::is_directory(assets)) {
        std::cerr << "Mini App assets directory not found: " << assets << '\n';
        return 1;
    }
    if (demo) return run_demo(assets);
    if (token.empty()) {
        std::cerr << "TELEGRAM_BOT_TOKEN is not set (or pass --token), or use --demo for the offline self-test\n";
        return 1;
    }

    asio::io_context io;
    auto state = std::make_shared<app_state>();
    state->token = token;
    http_server_options server_options;
    server_options.address = host;
    server_options.port = static_cast<std::uint16_t>(std::stoi(port_text));
    server_options.max_body_size = 64 * 1024;
    auto server = http_server::create(io.get_executor(), server_options);
    register_api_routes(*server, state);
    mini_app::serve(*server, "/", assets);

    if (mini_app_url.empty()) mini_app_url = "http://localhost:" + port_text;
    auto my_bot = bot::create(io.get_executor(), token);
    setup_mini_app_bot(my_bot, mini_app_url);
    my_bot->set_mini_app_menu("Открыть Mini App", mini_app_url, [](const error& err, bool) {
        if (err) std::cerr << "setChatMenuButton: " << err.message() << '\n';
    });
    polling_options polling;
    polling.updates.timeout_seconds = 30;
    polling.updates.allowed_updates = {"message", "callback_query"};
    my_bot->start_polling(polling);

    server->async_start([&](const boost::system::error_code& ec, const std::uint16_t port) {
        if (ec) {
            std::cerr << "http_server: " << ec.message() << '\n';
            io.stop();
            return;
        }
        std::cout << "Mini App server: http://" << host << ':' << port << "/\n"
                  << "Bot is polling; mini app URL for buttons: " << mini_app_url << '\n'
                  << "Telegram requires a public HTTPS URL for Mini Apps (set MINI_APP_URL behind a reverse proxy)\n";
    });
    io.run();
    return 0;
}
