// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Webhook Telegram bot on ashprenger::telegram: an http_server receives the updates from Telegram, checks the secret
// token and passes them to the bot dispatcher. The same handlers as in long polling work here.
//
// Run:
//   TELEGRAM_BOT_TOKEN=123456:ABC... WEBHOOK_SECRET=change-me PUBLIC_URL=https://bot.example.org \
//       ./example_telegram_webhook_bot
//   setWebhook is called when PUBLIC_URL is set: PUBLIC_URL + "/webhook".
// Offline self-test (no network, no token, used by CTest):
//   ./example_telegram_webhook_bot --demo

#include <ashprenger/telegram.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace asio = boost::asio;
using namespace ashprenger::telegram;

namespace {
    namespace json = ashprenger::json;
    std::string env_or(const char* name, const std::string& fallback = {}) {
        if (const char* value = std::getenv(name); value && *value) return value;
        return fallback;
    }

    void register_handlers(const std::shared_ptr<bot>& my_bot) {
        my_bot->on_command("start", [](const message_context& ctx, const std::vector<std::string>&) {
            ctx.reply("Привет! Бот работает через webhook на ashprenger::telegram.");
        });
        my_bot->on_command("ping", [](const message_context& ctx, const std::vector<std::string>&) {
            ctx.reply("pong 🏓");
        });
        my_bot->on_text([](const message_context& ctx) { ctx.reply("Эхо: " + ctx.msg.text.value_or("")); });
        my_bot->on_handler_error(
            [](const std::string& message) { std::cerr << "handler error: " << message << '\n'; });
    }

    int run_demo() {
        auto failures = std::make_shared<int>(0);
        auto check = [failures](const bool condition, const std::string& name) {
            if (!condition) {
                ++*failures;
                std::cout << "FAIL  " << name << '\n';
            }
        };

        asio::io_context io;
        http_server_options demo_server_options;
        demo_server_options.port = 0;
        auto server = http_server::create(io.get_executor(), demo_server_options);
        auto my_bot = bot::create(io.get_executor(), "demo:TOKEN");
        auto pings = std::make_shared<int>(0);
        my_bot->on_command("ping", [pings](const message_context&, const std::vector<std::string>&) { ++*pings; });
        my_bot->attach_webhook(*server, "/webhook", "demo-secret");
        server->add_route("GET", "/health", [](const http_request&, http_server::respond_cb respond) {
            respond(http_response::json(200, json::object{{"ok", true}}));
        });

        const std::string update_body = R"({"update_id":1,"message":{"message_id":1,"date":1,
            "chat":{"id":42,"type":"private"},"text":"/ping"}})";

        auto finish_after_dispatch = [&] {
            // The update is dispatched on the strand of the bot a moment after the 200 answer
            auto timer = std::make_shared<asio::steady_timer>(io);
            timer->expires_after(std::chrono::milliseconds(40));
            timer->async_wait([&, timer](const boost::system::error_code&) {
                const bool ok = *pings == 1 && *failures == 0;
                std::cout << (ok ? "example_telegram_webhook_bot demo ok\n" : "demo FAILED\n");
                io.stop();
            });
        };

        server->async_start([&](const boost::system::error_code& ec, const std::uint16_t port) {
            check(!ec && port != 0, "server started");
            http_client_options options;
            options.base_url = "http://127.0.0.1:" + std::to_string(port);
            options.request_timeout = std::chrono::seconds(5);
            auto client = http_client::create(io.get_executor(), options);

            auto send = std::make_shared<std::function<void(std::string, std::string,
                std::function<void(int, std::string)>)>>();
            *send = [client](std::string body, std::string secret,
                         std::function<void(int, std::string)> done) {
                http_client_request request;
                request.method = "POST";
                request.path = "/webhook";
                request.body = std::move(body);
                if (!secret.empty()) request.headers["X-Telegram-Bot-Api-Secret-Token"] = std::move(secret);
                client->async_request(std::move(request),
                    [done = std::move(done)](const boost::system::error_code& req_ec,
                        const http_client_response& response) {
                        if (req_ec) done(0, req_ec.message());
                        else done(response.status, response.body);
                    });
            };

            auto health = std::make_shared<std::function<void()>>();
            *health = [client, check, finish_after_dispatch] {
                http_client_request request;
                request.method = "GET";
                request.path = "/health";
                client->async_request(std::move(request),
                    [check, finish_after_dispatch](const boost::system::error_code& health_ec,
                        const http_client_response& health_response) {
                        check(!health_ec && health_response.status == 200, "health route works");
                        finish_after_dispatch();
                    });
            };

            (*send)(update_body, "wrong-secret", [check, health](int bad_status, const std::string&) {
                check(bad_status == 401, "wrong secret token rejected");
                (*health)();
            });
            (*send)(update_body, "demo-secret", [check](int status, const std::string&) {
                check(status == 200, "webhook update accepted");
            });
        });
        io.run();
        return *failures == 0 ? 0 : 1;
    }

} // namespace

int main(int argc, char** argv) {
    bool demo = false;
    std::string token = env_or("TELEGRAM_BOT_TOKEN");
    std::string host = env_or("HOST", "0.0.0.0");
    std::string port_text = env_or("PORT", "8080");
    std::string secret = env_or("WEBHOOK_SECRET");
    std::string public_url = env_or("PUBLIC_URL");

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--demo") demo = true;
        else if (arg == "--token" && i + 1 < argc) token = argv[++i];
        else if (arg == "--host" && i + 1 < argc) host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) port_text = argv[++i];
        else if (arg == "--secret" && i + 1 < argc) secret = argv[++i];
        else if (arg == "--public-url" && i + 1 < argc) public_url = argv[++i];
        else if (arg == "--help") {
            std::cout << "usage: " << argv[0]
                      << " [--token TOKEN] [--host HOST] [--port PORT] [--secret TOKEN] [--public-url URL] [--demo]\n";
            return 0;
        }
    }

    if (demo) return run_demo();
    if (token.empty()) {
        std::cerr << "TELEGRAM_BOT_TOKEN is not set (or pass --token), or use --demo for the offline self-test\n";
        return 1;
    }

    asio::io_context io;
    http_server_options server_options;
    server_options.address = host;
    server_options.port = static_cast<std::uint16_t>(std::stoi(port_text));
    auto server = http_server::create(io.get_executor(), server_options);
    auto my_bot = bot::create(io.get_executor(), token);
    my_bot->attach_webhook(*server, "/webhook", secret);
    register_handlers(my_bot);
    server->add_route("GET", "/health", [](const http_request&, http_server::respond_cb respond) {
        respond(http_response::json(200, json::object{{"ok", true}}));
    });

    server->async_start([&](const boost::system::error_code& ec, const std::uint16_t port) {
        if (ec) {
            std::cerr << "http_server: " << ec.message() << '\n';
            io.stop();
            return;
        }
        std::cout << "webhook server listens on " << host << ':' << port << "/webhook\n";
        if (!public_url.empty()) {
            while (public_url.size() > 1 && public_url.back() == '/') public_url.pop_back();
            my_bot->api_client()->set_webhook(public_url + "/webhook", secret, {"message", "callback_query"},
                false, [&](const error& err, bool ok) {
                    if (err || !ok) std::cerr << "setWebhook failed: " << err.message() << '\n';
                    else std::cout << "setWebhook: " << public_url << "/webhook\n";
                });
        } else {
            std::cout << "PUBLIC_URL is not set: call setWebhook yourself (Telegram requires HTTPS)\n";
        }
    });
    io.run();
    return 0;
}
