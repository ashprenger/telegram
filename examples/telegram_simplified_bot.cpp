// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// The ergonomic layer of ashprenger::telegram: context helpers (reply_html, answer_toast, typing),
// callback filters, middleware, dialogs, localization, command descriptions and lifecycle helpers.
//
// Run a real bot:
//   TELEGRAM_BOT_TOKEN=123456:ABC... MINI_APP_URL=https://example.org/app ./example_telegram_simplified_bot
// Offline self-test against an in-process mock Bot API (also registered in CTest):
//   ./example_telegram_simplified_bot --demo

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
using namespace std::chrono_literals;

namespace {
    namespace json = ashprenger::json;

    std::string env_or(const char* name, const std::string& fallback = {}) {
        if (const char* value = std::getenv(name); value && *value) return value;
        return fallback;
    }

    struct demo_stats {
        int starts {0};
        int texts {0};
        int likes {0};
        int votes {0};
        int pages {0};
        int dialogs {0};
        int middleware {0};
        std::string form_name;
    };

    l10n::catalog make_catalog() {
        l10n::catalog catalog("en");
        catalog.add("en", "welcome", "Hello, {name}! Commands: /start, /form, /help")
            .add("ru", "welcome", "Привет, {name}! Команды: /start, /form, /help")
            .add("en", "echo", "Echo: {text}")
            .add("ru", "echo", "Эхо: {text}")
            .add("en", "name_prompt", "What is your name?")
            .add("ru", "name_prompt", "Как вас зовут?")
            .add("en", "thanks", "Thanks, {name}!")
            .add("ru", "thanks", "Спасибо, {name}!");
        return catalog;
    }

    void setup_bot(const std::shared_ptr<bot>& my_bot, std::string mini_app_url,
        const std::shared_ptr<demo_stats>& stats) {
        const auto catalog = std::make_shared<l10n::catalog>(make_catalog());
        const auto dialogs = dialog_manager::create();

        // Middleware: logging/counting; logs every update and passes it to the next middleware/router
        my_bot->use([stats](middleware_context&, const std::function<void()>& next) {
            ++stats->middleware;
            next();
        });
        dialogs->attach(my_bot);

        my_bot->on_command("start", "Start the bot", [stats, catalog, mini_app_url](
                                                         const message_context& ctx,
                                                         const std::vector<std::string>&) {
            ++stats->starts;
            inline_keyboard_markup keyboard;
            keyboard.add_row({builders::callback_button("👍 Like", "like"),
                              builders::callback_button("🗳 Vote", "vote:yes")});
            if (!mini_app_url.empty())
                keyboard.add_row({builders::web_app_button("🚀 Open Mini App", mini_app_url)});
            send_options options = send_options{}.html().markup(keyboard);
            ctx.reply(ctx.tr(*catalog, "welcome", {{"name", ctx.msg.from ? ctx.msg.from->first_name : "friend"}}),
                std::move(options));
        });

        my_bot->on_command("form", "Fill a short dialog", [stats, catalog, dialogs](
                                                       const message_context& ctx,
                                                       const std::vector<std::string>&) {
            dialogs->ask(ctx, ctx.tr(*catalog, "name_prompt"), [stats, catalog](const message_context& answer) {
                stats->form_name = answer.text();
                answer.reply(answer.tr(*catalog, "thanks", {{"name", answer.text()}}));
            });
        });

        my_bot->on_command("help", "Show commands", [](const message_context& ctx,
                                               const std::vector<std::string>&) {
            ctx.reply_markdown("*Commands*\n/start — welcome\n/form — dialog\n/help — this help");
        });

        my_bot->on_callback("like", [stats](const callback_context& ctx) {
            ++stats->likes;
            ctx.answer_toast("Liked ❤️");
            ctx.edit_text("Thanks for the like!");
        });
        my_bot->on_callback_prefix("vote:", [stats](const callback_context& ctx) {
            ++stats->votes;
            ctx.answer_alert("Vote saved: " + ctx.data());
        });
        my_bot->on_callback_regex("^page:([0-9]+)$", [stats](const callback_context& ctx) {
            ++stats->pages;
            ctx.answer_toast("Page " + ctx.data().substr(5));
        });

        my_bot->on_web_app_data([](const web_app_context& ctx) {
            ctx.reply_html("Data from Mini App: <code>" + ctx.payload() + "</code>");
        });

        my_bot->on_text([stats, catalog](const message_context& ctx) {
            ++stats->texts;
            ctx.reply(ctx.tr(*catalog, "echo", {{"text", ctx.text()}}));
        });

        my_bot->on_polling_error([](const error& err) {
            std::cerr << "polling error: " << err.message() << '\n';
        });
        my_bot->on_handler_error([](const std::string& message) {
            std::cerr << "handler error: " << message << '\n';
        });
    }

    std::string message_update(const std::int64_t id, const std::string_view text, const std::string_view lang = "ru") {
        json::object message;
        message.set("message_id", id).set("date", 1700000000)
            .set("chat", json::object{{"id", 42}, {"type", "private"}, {"first_name", "Анна"}})
            .set("from", json::object{{"id", 42}, {"is_bot", false}, {"first_name", "Анна"},
                                      {"language_code", std::string(lang)}})
            .set("text", std::string(text));
        return json::object{{"update_id", id}, {"message", std::move(message)}}.dump();
    }

    std::string callback_update(const std::int64_t id, const std::string_view data) {
        json::object query;
        query.set("id", "cb-" + std::to_string(id))
            .set("from", json::object{{"id", 42}, {"is_bot", false}, {"first_name", "Анна"},
                                      {"language_code", "ru"}})
            .set("data", std::string(data))
            .set("message", json::object{{"message_id", 10}, {"date", 1700000000},
                                          {"chat", json::object{{"id", 42}, {"type", "private"}}}});
        return json::object{{"update_id", id}, {"callback_query", std::move(query)}}.dump();
    }

    int run_demo() {
        asio::io_context io;
        auto work = asio::make_work_guard(io.get_executor());
        auto mock = testing::mock_bot_api::create(io.get_executor());
        auto stats = std::make_shared<demo_stats>();

        mock->on("getMe", [](const auto&) {
            return json::value(json::parse_value(
                R"({"id":100,"is_bot":true,"first_name":"Demo","username":"DemoBot"})"));
        });
        mock->on("sendMessage", [](const testing::mock_bot_api::request_record& record) {
            json::object msg;
            msg.set("message_id", 1).set("date", 1)
                .set("chat", json::object{{"id", 42}, {"type", "private"}})
                .set("text", record.params.get<std::string>("text", ""));
            return json::value(std::move(msg));
        });
        mock->on("deleteWebhook", [](const auto&) { return json::value(true); });
        mock->on("setMyCommands", [](const auto&) { return json::value(true); });
        mock->on("setChatMenuButton", [](const auto&) { return json::value(true); });
        mock->on("editMessageText", [](const auto&) { return json::value(true); });
        mock->on("answerCallbackQuery", [](const auto&) { return json::value(true); });
        mock->on("getUpdates", [](const auto&) { return json::value(json::array {}); });

        std::shared_ptr<bot> my_bot;
        bool finished = false;
        std::vector<update> updates;
        auto parse_update = [](const std::string_view raw) { return update::from_json(json::parse_value(raw)); };
        updates.push_back(parse_update(message_update(1, "/start")));
        updates.push_back(parse_update(message_update(2, "привет")));
        updates.push_back(parse_update(callback_update(3, "like")));
        updates.push_back(parse_update(callback_update(4, "vote:yes")));
        updates.push_back(parse_update(callback_update(5, "page:42")));
        updates.push_back(parse_update(message_update(6, "/form")));
        updates.push_back(parse_update(message_update(7, "Анна")));
        mock->start([&](const boost::system::error_code& ec, const std::uint16_t) {
            if (ec) {
                std::cerr << "mock start failed: " << ec.message() << '\n';
                io.stop();
                return;
            }
            my_bot = mock->make_bot(io.get_executor());
            setup_bot(my_bot, "https://example.org/app", stats);
            my_bot->set_commands_from_handlers("ru");
            my_bot->set_mini_app_menu("Open App", "https://example.org/app");

            auto index = std::make_shared<std::size_t>(0);
            auto next = std::make_shared<std::function<void()>>();
            *next = [&, index, next] {
                if (*index >= updates.size()) {
                    auto timer = std::make_shared<asio::steady_timer>(io);
                    timer->expires_after(50ms);
                    timer->async_wait([&, timer](const boost::system::error_code&) {
                        const bool ok = stats->starts == 1 && stats->texts == 1 && stats->likes == 1 &&
                            stats->votes == 1 && stats->pages == 1 && stats->form_name == "Анна" &&
                            stats->middleware >= 7 && mock->request_count("setMyCommands") == 1 &&
                            mock->request_count("setChatMenuButton") == 1 &&
                            !mock->recorded("sendMessage").empty() &&
                            mock->request_count("answerCallbackQuery") == 3;
                        if (!ok) {
                            std::cout << "stats: starts=" << stats->starts << " texts=" << stats->texts
                                      << " likes=" << stats->likes << " votes=" << stats->votes
                                      << " pages=" << stats->pages << " form=" << stats->form_name
                                      << " middleware=" << stats->middleware
                                      << " send=" << mock->request_count("sendMessage")
                                      << " answers=" << mock->request_count("answerCallbackQuery") << '\n';
                        }
                        std::cout << (ok ? "example_telegram_simplified_bot demo ok\n" : "demo FAILED\n");
                        finished = ok;
                        work.reset();
                        io.stop();
                    });
                    return;
                }
                my_bot->async_dispatch(updates[(*index)++], [&, next] { (*next)(); });
            };
            (*next)();
        });
        io.run();
        return finished ? 0 : 1;
    }

} // namespace

int main(int argc, char** argv) {
    bool demo = false;
    std::string token = env_or("TELEGRAM_BOT_TOKEN");
    std::string mini_app_url = env_or("MINI_APP_URL");
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--demo") demo = true;
        else if (arg == "--token" && i + 1 < argc) token = argv[++i];
        else if (arg == "--web-app-url" && i + 1 < argc) mini_app_url = argv[++i];
        else if (arg == "--help") {
            std::cout << "usage: " << argv[0] << " [--token TOKEN] [--web-app-url URL] [--demo]\n";
            return 0;
        }
    }
    if (demo) return run_demo();
    if (token.empty()) {
        std::cerr << "TELEGRAM_BOT_TOKEN is not set (or pass --token), or use --demo\n";
        return 1;
    }

    asio::io_context io;
    auto my_bot = bot::create(io.get_executor(), token);
    auto stats = std::make_shared<demo_stats>();
    setup_bot(my_bot, mini_app_url, stats);
    my_bot->set_commands_from_handlers("ru");
    if (!mini_app_url.empty()) my_bot->set_mini_app_menu("Открыть приложение", mini_app_url);

    polling_options polling;
    polling.updates.timeout_seconds = 30;
    polling.updates.allowed_updates = {"message", "callback_query"};
    my_bot->start_polling_clean(polling, [](const error& err) {
        if (err) std::cerr << "start_polling_clean: " << err.message() << '\n';
    });
    std::cout << "simplified bot is running (Ctrl+C to stop)\n";
    run_bot(io, my_bot);
    return 0;
}
