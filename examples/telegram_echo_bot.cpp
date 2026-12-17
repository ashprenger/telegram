// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Long polling Telegram bot on ashprenger::telegram: commands, inline keyboards, callbacks, inline mode,
// reply keyboard with a Mini App button, web_app_data and the menu button.
//
// Run a real bot:
//   TELEGRAM_BOT_TOKEN=123456:ABC... MINI_APP_URL=https://example.org/app ./example_telegram_echo_bot
// Offline self-test (no network, no token, used by CTest):
//   ./example_telegram_echo_bot --demo

#include <ashprenger/telegram.hpp>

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
    struct counters {
        int start {0};
        int ping {0};
        int texts {0};
        int callbacks {0};
        int inline_queries {0};
        int web_app {0};
    };

    std::string env_or(const char* name, const std::string& fallback = {}) {
        if (const char* value = std::getenv(name); value && *value) return value;
        return fallback;
    }

    void setup_handlers(const std::shared_ptr<bot>& my_bot, const bool offline, std::string mini_app_url,
        const std::shared_ptr<counters>& stats) {
        auto send = [offline](const message_context& ctx, std::string text, send_options options = {},
                       api::message_cb callback = {}) {
            if (offline) return;
            ctx.reply(std::move(text), std::move(options), std::move(callback));
        };

        my_bot->on_command("start", [&, send, mini_app_url, stats](const message_context& ctx,
                                              const std::vector<std::string>& args) {
            ++stats->start;
            inline_keyboard_markup keyboard;
            keyboard.add_row({inline_keyboard_button::callback("👍 Нравится", "like"),
                              inline_keyboard_button::link("Документация", "https://core.telegram.org/bots/api")});
            if (!mini_app_url.empty())
                keyboard.add_row({inline_keyboard_button::mini_app("Открыть Mini App", mini_app_url)});

            send_options options;
            options.parse_mode = parse_modes::html;
            options.reply_markup = markup_json(keyboard);
            std::string text = "Привет, <b>" + (ctx.msg.from ? ctx.msg.from->first_name : "друг") + "</b>!\n"
                "Это демо-бот библиотеки <code>ashprenger::telegram</code>.";
            if (!args.empty()) text += "\nТвой аргумент: <code>" + args.front() + "</code>";
            send(ctx, std::move(text), std::move(options));
        });

        my_bot->on_command("ping", [&, send, stats](const message_context& ctx, const std::vector<std::string>&) {
            ++stats->ping;
            send(ctx, "pong 🏓");
        });

        my_bot->on_command("help", [&, send](const message_context& ctx, const std::vector<std::string>&) {
            send(ctx, "/start — приветствие и кнопки\n/ping — проверка связи\n"
                      "/keyboard — reply-клавиатура с кнопкой Mini App\n"
                      "/menu — кнопка меню бота с Mini App\nПросто напиши текст — бот повторит его.");
        });

        my_bot->on_command("keyboard", [&, send, mini_app_url](const message_context& ctx,
                                                const std::vector<std::string>&) {
            reply_keyboard_markup keyboard;
            keyboard.one_time_keyboard = true;
            keyboard.input_field_placeholder = "Выбери кнопку";
            keyboard.add_row({keyboard_button::contact("📱 Поделиться телефоном"),
                              keyboard_button::location("📍 Геолокация")});
            if (!mini_app_url.empty())
                keyboard.add_row({keyboard_button::mini_app("🚀 Открыть Mini App", mini_app_url)});
            send_options options;
            options.reply_markup = markup_json(keyboard);
            send(ctx, "Клавиатура обновлена. Кнопка Mini App вернёт данные сообщением web_app_data.",
                std::move(options));
        });

        my_bot->on_command("menu", [&, send, mini_app_url](const message_context& ctx,
                                            const std::vector<std::string>&) {
            if (!offline && !mini_app_url.empty()) {
                ctx.tg->set_chat_menu_button(menu_button_web_app {"Открыть приложение", {mini_app_url}}.to_json());
            }
            send(ctx, "Кнопка меню бота настроена.");
        });

        my_bot->on_callback_query([&, offline, stats](const callback_context& ctx) {
            ++stats->callbacks;
            const std::string data = ctx.query.data.value_or("");
            if (!offline) {
                ctx.answer(data == "like" ? "Спасибо! ❤️" : "Получено: " + data, false);
                if (data == "like" && ctx.query.message) {
                    ctx.tg->edit_message_text(ctx.query.message->chat.id, ctx.query.message->message_id,
                        "Спасибо за лайк! ❤️");
                }
            }
        });

        my_bot->on_inline_query([&, stats](const inline_context& ctx) {
            ++stats->inline_queries;
            if (offline) return;
            json::array results;
            results.push_back(json::object{
                {"type", "article"},
                {"id", "echo-1"},
                {"title", "Эхо: " + ctx.query.query},
                {"description", "Нажмите, чтобы отправить текст в чат"},
                {"input_message_content", json::object{{"message_text", "Ты выбрал: " + ctx.query.query}}},
            });
            ctx.answer(std::move(results));
        });

        my_bot->on_web_app_data([&, offline, stats](const web_app_context& ctx) {
            ++stats->web_app;
            if (offline) return;
            send_options options;
            options.parse_mode = parse_modes::html;
            ctx.reply("Пришло из Mini App (кнопка «" + ctx.data.button_text + "»):\n<code>" +
                          ctx.data.data + "</code>", std::move(options));
        });

        my_bot->on_text([&, send, stats](const message_context& ctx) {
            ++stats->texts;
            send(ctx, "Эхо: " + ctx.msg.text.value_or(""));
        });

        my_bot->on_message([&, send](const message_context& ctx) {
            send(ctx, "Я понимаю только текст, команды и данные Mini App. Попробуй /help.");
        });

        my_bot->on_polling_error([](const error& err) {
            std::cerr << "polling error: " << err.message();
            if (err.retry_after()) std::cerr << " (retry_after=" << *err.retry_after() << ")";
            std::cerr << '\n';
        });
        my_bot->on_handler_error([](const std::string& message) {
            std::cerr << "handler error: " << message << '\n';
        });
    }

    int run_demo() {
        asio::io_context io;
        auto my_bot = bot::create(io.get_executor(), "demo:TOKEN");
        auto stats = std::make_shared<counters>();
        setup_handlers(my_bot, true, "https://example.org/mini-app", stats);

        auto update_json = [](const std::string_view raw) {
            return update::from_json(json::parse_value(raw));
        };
        std::vector<update> updates;
        updates.push_back(update_json(R"({"update_id":1,"message":{"message_id":1,"date":1,
            "from":{"id":42,"is_bot":false,"first_name":"Анна"},
            "chat":{"id":42,"type":"private","first_name":"Анна"},
            "text":"/start demo"}})"));
        updates.push_back(update_json(R"({"update_id":2,"message":{"message_id":2,"date":1,
            "chat":{"id":42,"type":"private"},"text":"привет"}})"));
        updates.push_back(update_json(R"({"update_id":3,"message":{"message_id":3,"date":1,
            "chat":{"id":42,"type":"private"},
            "web_app_data":{"data":"{\"action\":\"ping\"}","button_text":"Открыть Mini App"}}})"));
        updates.push_back(update_json(R"({"update_id":4,"callback_query":{"id":"cb1",
            "from":{"id":42,"is_bot":false,"first_name":"Анна"},"data":"like"}})"));
        updates.push_back(update_json(R"({"update_id":5,"inline_query":{"id":"iq1",
            "from":{"id":42,"is_bot":false,"first_name":"Анна"},"query":"тест","offset":""}})"));

        auto index = std::make_shared<std::size_t>(0);
        auto next = std::make_shared<std::function<void()>>();
        *next = [&] {
            if (*index >= updates.size()) {
                const bool ok = stats->start == 1 && stats->texts == 1 && stats->web_app == 1 &&
                    stats->callbacks == 1 && stats->inline_queries == 1;
                std::cout << "demo: start=" << stats->start << " texts=" << stats->texts
                          << " web_app_data=" << stats->web_app << " callbacks=" << stats->callbacks
                          << " inline_queries=" << stats->inline_queries << '\n';
                std::cout << (ok ? "example_telegram_echo_bot demo ok\n" : "demo FAILED\n");
                io.stop();
                return;
            }
            my_bot->async_dispatch(updates[(*index)++], [&] { (*next)(); });
        };
        (*next)();
        io.run();
        return stats->start == 1 && stats->texts == 1 && stats->web_app == 1 && stats->callbacks == 1 &&
            stats->inline_queries == 1 ? 0 : 1;
    }

} // namespace

int main(int argc, char** argv) {
    bool demo = false;
    std::string token = env_or("TELEGRAM_BOT_TOKEN");
    std::string api_url = env_or("TELEGRAM_API_URL", "https://api.telegram.org");
    std::string mini_app_url = env_or("MINI_APP_URL");

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--demo") demo = true;
        else if (arg == "--token" && i + 1 < argc) token = argv[++i];
        else if (arg == "--api-url" && i + 1 < argc) api_url = argv[++i];
        else if (arg == "--web-app-url" && i + 1 < argc) mini_app_url = argv[++i];
        else if (arg == "--help") {
            std::cout << "usage: " << argv[0]
                      << " [--token TOKEN] [--api-url URL] [--web-app-url URL] [--demo]\n";
            return 0;
        }
    }

    if (demo) return run_demo();
    if (token.empty()) {
        std::cerr << "TELEGRAM_BOT_TOKEN is not set (or pass --token), or use --demo for the offline self-test\n";
        return 1;
    }

    asio::io_context io;
    api_options options;
    options.base_url = api_url;
    auto my_bot = bot::create(io.get_executor(), token, options);
    auto stats = std::make_shared<counters>();
    setup_handlers(my_bot, false, mini_app_url, stats);

    if (!mini_app_url.empty()) {
        my_bot->api_client()->set_chat_menu_button(
            menu_button_web_app {"Открыть приложение", {mini_app_url}}.to_json(),
            [](const error& err, bool) {
                if (err) std::cerr << "setChatMenuButton: " << err.message() << '\n';
            });
    }

    polling_options polling;
    polling.updates.timeout_seconds = 30;
    polling.updates.limit = 100;
    polling.updates.allowed_updates = {"message", "callback_query", "inline_query"};
    my_bot->start_polling(polling);
    std::cout << "echo bot is polling " << api_url << " (Ctrl+C to stop)\n";
    io.run();
    return 0;
}
