// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Tests of the simplified/ergonomic layer of ashprenger::telegram: context helpers, named args, generated methods,
// files and downloads, router/middleware, commands helpers, Mini App guard, awaitable, sync, dialogs, l10n,
// user cache and the public mock Bot API server. Runs on the loopback only.

#include <ashprenger/telegram.hpp>
#include <ashprenger/telegram/awaitable.hpp>
#include <ashprenger/telegram/sync.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>

namespace {
    using namespace ashprenger;
    using namespace ashprenger::telegram;
    namespace asio = boost::asio;
    using boost::system::error_code;
    using namespace std::chrono_literals;

    int failures = 0;

    void check(const bool condition, const std::string& name) {
        if (!condition) {
            ++failures;
            std::cout << "FAIL  " << name << std::endl;
        }
    }

    class fixture {
    public:
        fixture() : watchdog_(io_) {
            watchdog_.expires_after(15s);
            watchdog_.async_wait([this](const error_code& ec) {
                if (ec) return;
                timed_out_ = true;
                io_.stop();
            });
        }
        asio::io_context& io() { return io_; }
        void finish() {
            watchdog_.cancel();
            io_.stop();
        }
        void run() {
            io_.run();
            if (timed_out_) check(false, "watchdog: the test did not finish in 15 seconds");
        }

    private:
        asio::io_context io_;
        asio::steady_timer watchdog_;
        bool timed_out_ {false};
    };

    void wait_until(asio::io_context& io, const std::function<bool()>& predicate, const std::chrono::milliseconds timeout,
        std::function<void(bool)> done) {
        struct state {
            asio::steady_timer timer;
            std::chrono::steady_clock::time_point deadline;
            std::function<bool()> predicate;
            std::function<void(bool)> done;

            state(asio::io_context& context, const std::chrono::milliseconds limit, std::function<bool()> pred,
                std::function<void(bool)> finish)
                : timer(context), deadline(std::chrono::steady_clock::now() + limit), predicate(std::move(pred)),
                  done(std::move(finish)) {}

            void poll(const std::shared_ptr<state>& self) {
                if (predicate()) {
                    done(true);
                    return;
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    done(false);
                    return;
                }
                timer.expires_after(10ms);
                timer.async_wait([self](const error_code& ec) {
                    if (!ec) self->poll(self);
                });
            }
        };
        auto s = std::make_shared<state>(io, timeout, predicate, std::move(done));
        s->poll(s);
    }

    std::string update_message_json(const std::int64_t update_id, const std::int64_t message_id,
        const std::string_view text, const std::string_view language = "ru") {
        json::object message;
        message.set("message_id", message_id).set("date", 1700000000);
        message.set("chat", json::object{{"id", 42}, {"type", "private"}, {"first_name", "Анна"}});
        json::object from;
        from.set("id", 42).set("is_bot", false).set("first_name", "Анна").set("language_code", std::string(language));
        message.set("from", std::move(from));
        if (!text.empty()) message.set("text", std::string(text));
        json::object update;
        update.set("update_id", update_id).set("message", std::move(message));
        return update.dump();
    }

    std::string callback_update_json(const std::int64_t update_id, const std::string_view data) {
        json::object query;
        query.set("id", "cb-" + std::to_string(update_id))
            .set("from", json::object{{"id", 42}, {"is_bot", false}, {"first_name", "Анна"}, {"language_code", "ru"}})
            .set("data", std::string(data))
            .set("message", json::object{{"message_id", 10}, {"date", 1700000000},
                        {"chat", json::object{{"id", 42}, {"type", "private"}}}});
        json::object update;
        update.set("update_id", update_id).set("callback_query", std::move(query));
        return update.dump();
    }

    json::value message_result(const std::string_view text, const std::int64_t id = 10) {
        json::object msg;
        msg.set("message_id", id).set("date", 1700000000)
            .set("chat", json::object{{"id", 42}, {"type", "private"}})
            .set("text", std::string(text));
        return std::move(msg);
    }

    // Valid initData signed by the bot token with the library's crypto primitives (the validation itself is tested in
    // telegram_test.cpp with an independent implementation)
    std::string make_init_data(const std::string& token, const std::string& user_json = {},
        const std::int64_t auth_date = 1700000000) {
        std::map<std::string, std::string> fields;
        fields["auth_date"] = std::to_string(auth_date);
        fields["query_id"] = "AAHdF6IQAAAAAN0XohDhrOrc";
        fields["start_param"] = "promo";
        fields["chat_instance"] = "chat-instance";
        if (!user_json.empty()) fields["user"] = user_json;
        std::string check_string;
        for (const auto& [key, value] : fields) {
            if (!check_string.empty()) check_string.push_back('\n');
            check_string.append(key).push_back('=');
            check_string.append(value);
        }
        const std::string secret = detail::hmac_sha256("WebAppData", token);
        fields["hash"] = detail::hex_encode(detail::hmac_sha256(secret, check_string));
        std::string query;
        for (const auto& [key, value] : fields) {
            if (!query.empty()) query.push_back('&');
            query.append(mini_app::form_encode(key)).push_back('=');
            query.append(mini_app::form_encode(value));
        }
        return query;
    }

    std::filesystem::path make_temp_dir(const std::string& name) {
        const auto path = std::filesystem::temp_directory_path() /
            ("ashprenger_extras_" + name + "_" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(path);
        return path;
    }

    struct threaded_mock {
        asio::io_context io;
        asio::executor_work_guard<asio::io_context::executor_type> work;
        std::thread thread;
        std::shared_ptr<testing::mock_bot_api> mock;
        std::mutex mutex;
        std::condition_variable cv;
        bool started {false};
        error_code start_error;
        std::uint16_t port {0};

        threaded_mock() : work(asio::make_work_guard(io)) {
            mock = testing::mock_bot_api::create(io.get_executor());
            thread = std::thread([this] { io.run(); });
        }

        void start() {
            mock->start([this](const error_code& ec, const std::uint16_t p) {
                {
                    std::lock_guard lock(mutex);
                    start_error = ec;
                    port = p;
                    started = true;
                }
                cv.notify_all();
            });
            std::unique_lock lock(mutex);
            cv.wait(lock, [this] { return started; });
        }

        ~threaded_mock() {
            mock->stop();
            work.reset();
            io.stop();
            if (thread.joinable()) thread.join();
        }
    };

    // ================================================================= 1. builders, models, l10n, cache, files
    // Ergonomic helpers: builders, callback_data validation, fluent send_options, message/update getters
    void test_synchronous_helpers() {
        // Builders and validation
        const auto keyboard = builders::inline_keyboard({
            {builders::callback_button("A", "a"), builders::url_button("B", "https://example.org")},
            {builders::web_app_button("Open", "https://example.org/app")},
        });
        const auto keyboard_json = keyboard.to_json();
        check(keyboard_json.at("inline_keyboard").size() == 2 &&
              keyboard_json.at("inline_keyboard")[1][0].at_path("web_app.url").as_string() == "https://example.org/app",
            "builders::inline_keyboard");
        bool threw = false;
        try {
            (void) builders::callback_button("bad", std::string(65, 'x'));
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "callback_data longer than 64 bytes rejected");
        threw = false;
        try {
            (void) builders::callback_button("bad", "");
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "empty callback_data rejected");

        check(builders::valid_callback_data("abc") && !builders::valid_callback_data(""), "valid_callback_data");

        const auto reply = builders::reply_keyboard({
            {builders::text_button("T"), builders::contact_button("C")},
            {builders::location_button("L"), builders::reply_web_app_button("W", "https://example.org/app")},
        });
        check(reply.to_json().at("keyboard").size() == 2 &&
              reply.to_json().at("keyboard")[1][1].contains("web_app"),
            "builders::reply_keyboard");

        const auto article = builders::inline_result::article("id1", "Title", "<b>Text</b>", "Desc",
            parse_mode::html);
        check(article.get<std::string>("type", "") == "article" &&
              article.at_path("input_message_content.parse_mode").as_string() == "HTML",
            "inline_result::article");
        const auto photo = builders::inline_result::photo("p1", "https://example.org/a.jpg");
        check(photo.get<std::string>("type", "") == "photo" &&
              photo.get<std::string>("photo_url", "") == "https://example.org/a.jpg", "inline_result::photo");
        const auto document = builders::inline_result::document("d1", "https://example.org/a.pdf", "application/pdf");
        check(document.get<std::string>("type", "") == "document" &&
              document.get<std::string>("mime_type", "") == "application/pdf", "inline_result::document");

        check(std::string_view(parse_mode_name(parse_mode::html)) == "HTML" &&
              std::string_view(parse_mode_name(parse_mode::markdown)) == "Markdown" &&
              std::string_view(parse_mode_name(parse_mode::markdown_v2)) == "MarkdownV2" &&
              std::string_view(parse_mode_name(parse_mode::none)).empty(), "parse_mode_name");

        // Fluent send_options
        send_options options;
        options.html().silent().protect().disable_preview().reply_to(7).thread(8).markup(keyboard).param("custom", 5);
        check(options.parse_mode && *options.parse_mode == "HTML", "send_options::html");
        check(options.disable_notification && *options.disable_notification, "send_options::silent");
        check(options.protect_content && *options.protect_content, "send_options::protect");
        check(options.disable_web_page_preview && *options.disable_web_page_preview, "send_options::disable_preview");
        check(options.reply_to_message_id && *options.reply_to_message_id == 7, "send_options::reply_to");
        check(options.message_thread_id && *options.message_thread_id == 8, "send_options::thread");
        check(options.reply_markup && options.reply_markup->is_object(), "send_options::markup");
        check(options.extra.get<int>("custom", 0) == 5, "send_options::param");
        link_preview_options preview;
        preview.is_disabled = true;
        preview.url = "https://example.org";
        reply_parameters reply_params;
        reply_params.message_id = 12;
        reply_params.quote = "цитата";
        options.link_preview(preview).reply(reply_params);
        check(options.extra.contains("link_preview_options") &&
              options.extra.at("link_preview_options").get<bool>("is_disabled", false) &&
              options.extra.at("link_preview_options").get<std::string>("url", "") == "https://example.org",
            "send_options::link_preview");
        check(options.extra.contains("reply_parameters") &&
              options.extra.at("reply_parameters").get<std::int64_t>("message_id", 0) == 12 &&
              options.extra.at("reply_parameters").get<std::string>("quote", "") == "цитата",
            "send_options::reply parameters");
        check(options.parse(parse_mode::markdown_v2).parse_mode == "MarkdownV2", "send_options::parse enum");
        options.parse(parse_mode::none);
        check(!options.parse_mode.has_value(), "send_options::parse none resets");

        // Message / update convenience
        const auto message = message::from_json(json::parse_value(R"({
            "message_id": 5,
            "from": {"id": 7, "is_bot": false, "first_name": "Анна"},
            "chat": {"id": -100, "type": "supergroup", "title": "Клуб"},
            "date": 1,
            "caption": "Caption",
            "document": {"file_id": "doc-1", "file_unique_id": "u", "file_name": "a.pdf"},
            "photo": [
                {"file_id": "small", "file_unique_id": "s", "width": 90, "height": 60},
                {"file_id": "big", "file_unique_id": "b", "width": 320, "height": 240}
            ]
        })"));
        check(message.chat_id() == -100 && message.sender_id() == 7 && !message.is_private(), "message ids/type");
        check(message.text_or_empty().empty() && message.caption_or_empty() == "Caption", "message text/caption");
        check(message.document_file_id() == "doc-1", "message document_file_id");
        check(message.photo_best() && message.photo_best()->file_id == "big" && message.photo_file_id() == "big",
            "message photo_best");

        const auto cb_update = update::from_json(json::parse_value(callback_update_json(1, "like")));
        check(cb_update.user() && cb_update.user()->id == 42 && cb_update.chat_id() == 42, "update user/chat_id");
        const auto msg_update = update::from_json(json::parse_value(update_message_json(2, 1, "hi")));
        check(msg_update.user() && msg_update.user()->language_code &&
              *msg_update.user()->language_code == "ru" && msg_update.chat_id() == 42, "update from message");

        const bot_command command {"start", "Запуск"};
        const auto command_roundtrip = bot_command::from_json(command.to_json());
        check(command_roundtrip.command == "start" && command_roundtrip.description == "Запуск", "bot_command roundtrip");
        const auto member = chat_member::from_json(json::parse_value(
            R"({"status":"administrator","user":{"id":9,"is_bot":false,"first_name":"Bob"},"custom_title":"Admin"})"));
        check(member.status == "administrator" && member.user().id == 9 && member.custom_title == "Admin",
            "chat_member parse");

        // Bot API boolean/integer fields in User and Contact plus a full User roundtrip
        const auto bot_user = user::from_json(json::parse_value(
            R"({"id":5,"is_bot":true,"first_name":"Bot","added_to_attachment_menu":true,"can_connect_to_business":true})"));
        check(bot_user.added_to_attachment_menu && *bot_user.added_to_attachment_menu &&
              bot_user.can_connect_to_business && bot_user.to_json().get<bool>("can_connect_to_business", false) &&
              bot_user.to_json().get<bool>("added_to_attachment_menu", false),
            "user boolean fields and roundtrip");
        const auto shared_contact = contact::from_json(json::parse_value(
            R"({"phone_number":"+100","first_name":"Ann","user_id":4242})"));
        check(shared_contact.user_id && *shared_contact.user_id == 4242, "contact numeric user_id");

        // l10n
        l10n::catalog catalog("en");
        catalog.add("en", "greet", "Hello, {name}!").add("ru", "greet", "Привет, {name}!");
        catalog.add_many("ru", {{"bye", "Пока"}, {"only_ru", "Только русский"}});
        check(catalog.tr("ru-RU", "greet", {{"name", "Анна"}}) == "Привет, Анна!", "l10n ru-RU with placeholder");
        check(catalog.tr("de-DE", "greet", {{"name", "Bob"}}) == "Hello, Bob!", "l10n fallback en");
        check(catalog.tr("ru", "only_ru") == "Только русский", "l10n add_many");
        check(catalog.tr("ru", "missing") == "missing", "l10n missing key");
        check(catalog.has("ru", "bye") && !catalog.has("en", "bye"), "l10n has");

        // user cache
        user_cache cache(40ms);
        user u;
        u.id = 42;
        u.first_name = "Анна";
        u.username = "anna";
        cache.remember(u);
        check(cache.find(42) && cache.find(42)->username == "anna" && cache.contains(42) && cache.size() == 1,
            "user_cache remember/find");
        cache.remember(update::from_json(json::parse_value(callback_update_json(3, "x"))));
        check(cache.contains(42) && cache.size() == 1, "user_cache remembers same user");
        user second;
        second.id = 43;
        second.first_name = "Bob";
        cache.remember(second);
        check(cache.size() == 2, "user_cache second user");
        cache.erase(43);
        check(!cache.contains(43) && cache.size() == 1, "user_cache erase");
        std::this_thread::sleep_for(60ms);
        check(!cache.find(42) && cache.size() == 0, "user_cache ttl expiry");
        user_cache bounded(std::chrono::hours(1), 2);
        for (std::int64_t id = 1; id <= 3; ++id) {
            user item;
            item.id = id;
            item.first_name = "U" + std::to_string(id);
            bounded.remember(item);
        }
        check(bounded.size() == 2 && !bounded.contains(1) && bounded.contains(2) && bounded.contains(3),
            "user_cache max_entries evicts the oldest entry");

        // file_source
        check(file_source::guess_content_type("cat.PNG") == "image/png" &&
              file_source::guess_content_type("report.pdf") == "application/pdf" &&
              file_source::guess_content_type("unknown.xyz") == "application/octet-stream", "file_source mime");
        const auto from_data = file_source::from_data("note.txt", "hello");
        check(from_data.content_type == "text/plain" && from_data.read() == "hello" && !from_data.from_file(),
            "file_source from_data");
        const auto temp = make_temp_dir("file_source");
        {
            std::ofstream(temp / "image.png", std::ios::binary) << "PNGDATA";
        }
        const auto from_path = file_source::from_path(temp / "image.png");
        check(from_path.from_file() && from_path.filename == "image.png" && from_path.content_type == "image/png" &&
              from_path.read() == "PNGDATA", "file_source from_path");
        const auto missing = file_source::from_path(temp / "missing.txt");
        bool file_threw = false;
        try {
            (void) missing.read();
        } catch (const std::exception&) {
            file_threw = true;
        }
        check(file_threw, "file_source missing file throws");
        std::error_code ignored;
        std::filesystem::remove_all(temp, ignored);
    }

    // ================================================================= 2. named args, new methods, generated methods
    // Named *_args structs, typed methods and generated::* wrappers against the mock Bot API
    void test_api_args_and_methods() {
        fixture fx;
        auto mock = testing::mock_bot_api::create(fx.io().get_executor());
        std::map<std::string, json::value> last_params;

        mock->on("sendMessage", [&](const testing::mock_bot_api::request_record& record) {
            last_params["sendMessage"] = record.params;
            return message_result(record.params.get<std::string>("text", ""), 10);
        });
        mock->on("editMessageText", [](const auto&) { return json::value(true); });
        mock->on("deleteMessage", [](const auto&) { return json::value(true); });
        mock->on("sendChatAction", [](const auto&) { return json::value(true); });
        mock->on("answerCallbackQuery", [&](const testing::mock_bot_api::request_record& record) {
            last_params["answerCallbackQuery"] = record.params;
            return json::value(true);
        });
        mock->on("answerInlineQuery", [](const auto&) { return json::value(true); });
        mock->on("setWebhook", [&](const testing::mock_bot_api::request_record& record) {
            last_params["setWebhook"] = record.params;
            return json::value(true);
        });
        mock->on("setChatMenuButton", [&](const testing::mock_bot_api::request_record& record) {
            last_params["setChatMenuButton"] = record.params;
            return json::value(true);
        });
        mock->on("copyMessage", [](const auto&) { return json::value(json::object{{"message_id", 77}}); });
        mock->on("sendMediaGroup", [](const auto&) {
            json::array messages;
            messages.push_back(message_result("one", 1));
            messages.push_back(message_result("two", 2));
            return json::value(std::move(messages));
        });
        mock->on("setMyCommands", [&](const testing::mock_bot_api::request_record& record) {
            last_params["setMyCommands"] = record.params;
            return json::value(true);
        });
        mock->on("getMyCommands", [](const auto&) {
            json::array commands;
            commands.push_back(json::object{{"command", "start"}, {"description", "Start"}});
            commands.push_back(json::object{{"command", "help"}, {"description", "Help"}});
            return json::value(std::move(commands));
        });
        mock->on("getChat", [](const auto&) {
            return json::value(json::object{{"id", 42}, {"type", "private"}, {"username", "anna"}});
        });
        mock->on("getChatMember", [](const auto&) {
            return json::value(json::parse_value(
                R"({"status":"member","user":{"id":42,"is_bot":false,"first_name":"Анна"}})"));
        });
        mock->on("banChatMember", [](const auto&) { return json::value(true); });
        mock->on("unbanChatMember", [](const auto&) { return json::value(true); });
        mock->on("pinChatMessage", [](const auto&) { return json::value(true); });
        mock->on("unpinChatMessage", [](const auto&) { return json::value(true); });
        mock->on("sendPoll", [&](const testing::mock_bot_api::request_record& record) {
            last_params["sendPoll"] = record.params;
            return json::value(true);
        });
        mock->on_error("errorMethod", 429, "Too Many Requests", json::object{{"retry_after", 2}});

        mock->start([&](const error_code& ec, const std::uint16_t port) {
            check(!ec && port != 0, "mock server started");
            auto tg = mock->make_api(fx.io().get_executor());
            const auto keyboard = builders::inline_keyboard({
                {builders::callback_button("Yes", "yes"), builders::web_app_button("App", "https://e.org/app")}});
            send_message_args message_args;
            message_args.chat_id = chat_id(42);
            message_args.text = "Hello";
            message_args.parse_mode = parse_mode_name(parse_mode::html);
            message_args.reply_markup = keyboard.to_json();
            message_args.extra.set("custom_flag", true);
            tg->send_message(message_args, [&, tg](const error& err, const message& msg) {
                check(err.ok() && msg.message_id == 10 && msg.text == "Hello", "send_message(args) result");
                check(last_params["sendMessage"].get<std::string>("parse_mode", "") == "HTML" &&
                      last_params["sendMessage"].get<bool>("custom_flag", false) &&
                      last_params["sendMessage"].at("reply_markup").contains("inline_keyboard"),
                    "send_message(args) parameters");

                send_media_group_args group;
                group.chat_id = chat_id("@channel");
                group.media = {input_media::photo("photo-id", "cap1"), input_media::video("video-id", "cap2")};
                group.disable_notification = true;
                tg->send_media_group(group, [&, tg](const error& group_err, const std::vector<message>& messages) {
                    check(group_err.ok() && messages.size() == 2 && messages[1].message_id == 2,
                        "send_media_group result");
                    const auto group_record = mock->recorded("sendMediaGroup").back();
                    check(group_record.params.at("media").size() == 2 &&
                          group_record.params.at("media")[0].at_path("type").as_string() == "photo" &&
                          group_record.params.at("media")[1].get<std::string>("type", "") == "video" &&
                          group_record.params.get<bool>("disable_notification", false),
                        "send_media_group parameters");

                    tg->set_my_commands({{"start", "Start bot"}, {"help", "Help"}}, "ru",
                        [&, tg](const error& cmd_err, bool ok) {
                            check(cmd_err.ok() && ok, "set_my_commands list result");
                            check(last_params["setMyCommands"].get<std::string>("language_code", "") == "ru" &&
                                  last_params["setMyCommands"].at("commands").size() == 2,
                                "set_my_commands parameters");
                            tg->get_my_commands([&, tg](const error& get_err,
                                                    const std::vector<bot_command>& commands) {
                                check(get_err.ok() && commands.size() == 2 && commands[0].command == "start",
                                    "get_my_commands");

                                copy_message_args copy;
                                copy.chat_id = chat_id(42);
                                copy.from_chat_id = chat_id(-100);
                                copy.message_id = 5;
                                copy.caption = "copied";
                                tg->copy_message(copy, [&, tg](const error& copy_err, std::int64_t id) {
                                    check(copy_err.ok() && id == 77, "copy_message result");

                                    tg->get_chat(chat_id(42), [&, tg](const error& chat_err, const chat& info) {
                                        check(chat_err.ok() && info.id == 42 && info.username == "anna", "get_chat");
                                        tg->get_chat_member(get_chat_member_args{chat_id(42), 42},
                                            [&, tg](const error& member_err, const chat_member& member) {
                                                check(member_err.ok() && member.status == "member" &&
                                                      member.user().id == 42, "get_chat_member");
                                                ban_chat_member_args ban;
                                                ban.chat_id = chat_id(42);
                                                ban.user_id = 42;
                                                ban.revoke_messages = true;
                                                tg->ban_chat_member(ban, [&, tg](const error& ban_err, bool ok) {
                                                    check(ban_err.ok() && ok, "ban_chat_member");
                                                    tg->unban_chat_member(chat_id(42), 42, true,
                                                        [&, tg](const error& unban_err, bool ok2) {
                                                            check(unban_err.ok() && ok2, "unban_chat_member");
                                                            pin_chat_message_args pin{chat_id(42), 5, true};
                                                            tg->pin_chat_message(pin,
                                                                [&, tg](const error& pin_err, bool ok3) {
                                                                    check(pin_err.ok() && ok3, "pin_chat_message");
                                                                    tg->unpin_chat_message(chat_id(42), 5,
                                                                        [&, tg](const error& unpin_err, bool ok4) {
                                                                            check(unpin_err.ok() && ok4, "unpin_chat_message");
                                                                            set_webhook_args webhook;
                                                                            webhook.url = "https://example.org/webhook";
                                                                            webhook.secret_token = "secret";
                                                                            webhook.allowed_updates = {"message"};
                                                                            webhook.extra.set("max_connections", 40);
                                                                            tg->set_webhook(webhook,
                                                                                [&, tg](const error& hook_err, bool ok5) {
                                                                                    check(hook_err.ok() && ok5, "set_webhook(args)");
                                                                                    check(last_params["setWebhook"].get<std::string>("secret_token", "") == "secret" &&
                                                                                          last_params["setWebhook"].get<int>("max_connections", 0) == 40,
                                                                                        "set_webhook parameters");
                                                                                    set_chat_menu_button_args menu;
                                                                                    menu.chat_id = 42;
                                                                                    menu.menu_button = menu_button_web_app{
                                                                                        "App", {"https://e.org/app"}}.to_json();
                                                                                    tg->set_chat_menu_button(menu,
                                                                                        [&, tg](const error& menu_err, bool ok6) {
                                                                                            check(menu_err.ok() && ok6, "set_chat_menu_button(args)");
                                                                                            check(last_params["setChatMenuButton"].get<std::int64_t>("chat_id", 0) == 42,
                                                                                                "menu chat_id");

                                                                                            generated::send_poll_args poll;
                                                                                            poll.chat_id = chat_id(42);
                                                                                            poll.question = "Question?";
                                                                                            poll.options = {"A", "B"};
                                                                                            poll.is_anonymous = true;
                                                                                            generated::send_poll(tg, poll,
                                                                                                [&, tg](const error& poll_err,
                                                                                                    const json::value&) {
                                                                                                    check(poll_err.ok(), "generated send_poll");
                                                                                                    const auto& params = last_params["sendPoll"];
                                                                                                    check(params.get<std::string>("question", "") == "Question?" &&
                                                                                                          params.at("options").size() == 2 &&
                                                                                                          params.get<bool>("is_anonymous", false) &&
                                                                                                          !params.contains("type"),
                                                                                                        "generated send_poll parameters");

                                                                                                    tg->async_call("errorMethod", {},
                                                                                                        [&](const error& api_err,
                                                                                                            const json::value&) {
                                                                                                            check(api_err.code == make_error_code(errc::api_error) &&
                                                                                                                  api_err.api_code == 429 && api_err.retry_after() &&
                                                                                                                  *api_err.retry_after() == 2,
                                                                                                                "API error with parameters");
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
                                });
                            });
                        });
                });
            });
        });
        fx.run();
    }

    // ================================================================= 3. files, uploads, downloads
    // file_source uploads from memory/disk and download_file/download_file_to_path
    void test_api_files_and_downloads() {
        fixture fx;
        auto mock = testing::mock_bot_api::create(fx.io().get_executor());
        const auto temp = make_temp_dir("api_files");
        const std::string photo_bytes = "PHOTO-BYTES-123";
        const std::string document_bytes = "DOCUMENT-BYTES-456";
        {
            std::ofstream(temp / "cat.png", std::ios::binary) << photo_bytes;
        }
        std::string multipart_body;
        std::string multipart_content_type;
        mock->on("sendPhoto", [&](const testing::mock_bot_api::request_record& record) {
            multipart_body = record.body;
            multipart_content_type = record.raw.header("content-type").value_or("");
            return message_result("photo uploaded", 12);
        });
        mock->on("sendDocument", [&](const testing::mock_bot_api::request_record& record) {
            multipart_body = record.body;
            multipart_content_type = record.raw.header("content-type").value_or("");
            return message_result("document uploaded", 13);
        });
        mock->on_http("getFile", [](const http_request& request) {
            const auto params = json::parse_value(request.body);
            if (params.get<std::string>("file_id", "") == "missing")
                return testing::mock_bot_api::error_response(400, "Bad Request: invalid file_id");
            return testing::mock_bot_api::ok_response(json::parse_value(
                R"({"file_id":"f1","file_unique_id":"u1","file_size":14,"file_path":"docs/a.txt"})"));
        });
        mock->on_file("docs/a.txt", "hello download");
        

        mock->start([&](const error_code& ec, const std::uint16_t port) {
            check(!ec && port != 0, "files mock started");
            auto tg = mock->make_api(fx.io().get_executor());

            const auto source = file_source::from_path(temp / "cat.png");
            tg->send_photo(42, source, "cat caption", send_options{}.html(),
                [&, tg](const error& err, const message& msg) {
                    check(err.ok() && msg.message_id == 12 && msg.text == "photo uploaded", "send_photo(file_source)");
                    check(multipart_content_type.find("multipart/form-data; boundary=") == 0, "photo multipart type");
                    check(multipart_body.find("name=\"photo\"; filename=\"cat.png\"") != std::string::npos &&
                          multipart_body.find("Content-Type: image/png") != std::string::npos &&
                          multipart_body.find(photo_bytes) != std::string::npos &&
                          multipart_body.find("cat caption") != std::string::npos,
                        "photo multipart content");

                    const auto document = file_source::from_data("report.txt", document_bytes);
                    send_document_args args;
                    args.chat_id = chat_id(42);
                    args.media = document;
                    args.caption = "doc caption";
                    tg->send_document(args, [&, tg](const error& doc_err, const message& doc_msg) {
                        check(doc_err.ok() && doc_msg.message_id == 13, "send_document(args file_source)");
                        check(multipart_body.find("name=\"document\"; filename=\"report.txt\"") != std::string::npos &&
                              multipart_body.find("Content-Type: text/plain") != std::string::npos &&
                              multipart_body.find(document_bytes) != std::string::npos &&
                              multipart_body.find("doc caption") != std::string::npos,
                            "document multipart content");

                        tg->send_document(42, file_source::from_path(temp / "missing.bin"),
                            [&, tg](const error& file_err, const message&) {
                                check(file_err.code == make_error_code(errc::file_error), "missing upload file error");

                                tg->download_file("docs/a.txt", [&, tg](const error& dl_err, const std::string& data) {
                                    check(dl_err.ok() && data == "hello download", "download_file by path");
                                    const auto target = temp / "downloaded.txt";
                                    tg->download_file_to_path("docs/a.txt", target,
                                        [&, tg, target](const error& write_err, bool ok) {
                                            std::ifstream input(target, std::ios::binary);
                                            const std::string written((std::istreambuf_iterator<char>(input)),
                                                std::istreambuf_iterator<char>());
                                            check(write_err.ok() && ok && written == "hello download",
                                                "download_file_to_path");
                                            tg->download_file_by_id("f1",
                                                [&, tg](const error& id_err, const std::string& id_data) {
                                                    check(id_err.ok() && id_data == "hello download",
                                                        "download_file_by_id");
                                                    tg->get_file("missing",
                                                        [&](const error& missing_err, const file&) {
                                                            check(missing_err.api_code == 400,
                                                                "get_file API error");
                                                            fx.finish();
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

    // sendMediaGroup with local files (attach://fileN multipart parts) and mixed media
    void test_media_group_upload() {
        fixture fx;
        auto mock = testing::mock_bot_api::create(fx.io().get_executor());
        const auto temp = make_temp_dir("media_group");
        {
            std::ofstream(temp / "one.png", std::ios::binary) << "ONEBYTES";
        }
        std::string multipart_body;
        std::string multipart_type;
        mock->on("sendMediaGroup", [&](const testing::mock_bot_api::request_record& record) {
            multipart_body = record.body;
            multipart_type = record.raw.header("content-type").value_or("");
            json::array messages;
            messages.push_back(message_result("one", 1));
            messages.push_back(message_result("two", 2));
            return json::value(std::move(messages));
        });
        mock->start([&](const error_code& ec, const std::uint16_t) {
            check(!ec, "media group mock started");
            auto tg = mock->make_api(fx.io().get_executor());
            std::vector<upload_media> media;
            media.push_back(upload_media::photo(file_source::from_path(temp / "one.png"), "first"));
            media.push_back(upload_media::video(std::string("video-file-id"), "second"));
            tg->send_media_group_upload(chat_id(42), std::move(media), 7, true,
                [&](const error& err, const std::vector<message>& messages) {
                    check(err.ok() && messages.size() == 2 && messages[0].message_id == 1,
                        "send_media_group_upload result");
                    check(multipart_type.find("multipart/form-data; boundary=") == 0, "media group multipart type");
                    check(multipart_body.find("name=\"file0\"; filename=\"one.png\"") != std::string::npos &&
                          multipart_body.find("ONEBYTES") != std::string::npos &&
                          multipart_body.find("attach://file0") != std::string::npos &&
                          multipart_body.find("video-file-id") != std::string::npos &&
                          multipart_body.find("first") != std::string::npos,
                        "media group multipart payload");
                    fx.finish();
                });
        });
        fx.run();
        std::error_code ignored;
        std::filesystem::remove_all(temp, ignored);
    }

    // ================================================================= 4. router: filters, middleware, context helpers
    // Context helpers (reply/edit/typing), command listeners, callback filters, middleware and off()
    void test_router_and_contexts() {
        fixture fx;
        auto mock = testing::mock_bot_api::create(fx.io().get_executor());
        auto stats = std::make_shared<std::map<std::string, int>>();
        std::vector<std::string> order;
        std::shared_ptr<bot> my_bot;
        std::vector<update> updates;
        bot::subscription_id multi2 = 0;
        std::shared_ptr<std::size_t> update_index;
        std::shared_ptr<std::function<void()>> next_update;
        mock->on("sendMessage", [&](const testing::mock_bot_api::request_record& record) {
            return message_result(record.params.get<std::string>("text", ""), 20);
        });
        mock->on("editMessageText", [](const auto&) { return json::value(true); });
        mock->on("deleteMessage", [](const auto&) { return json::value(true); });
        mock->on("sendChatAction", [](const auto&) { return json::value(true); });
        mock->on("answerCallbackQuery", [](const auto&) { return json::value(true); });
        mock->on("sendPhoto", [](const auto&) { return message_result("photo", 21); });

        mock->start([&](const error_code& ec, const std::uint16_t) {
            check(!ec, "router mock started");
            my_bot = mock->make_bot(fx.io().get_executor());

            const auto mw1 = my_bot->use([&](middleware_context& context, const std::function<void()>& next) {
                order.push_back("mw1");
                check(context.msg != nullptr || context.query != nullptr, "middleware sees payload");
                next();
            });
            my_bot->use([&](middleware_context& context, const std::function<void()>& next) {
                order.push_back("mw2");
                if (context.msg && context.msg->text && *context.msg->text == "/blocked") {
                    order.push_back("consumed");
                    return;
                }
                next();
            });
            check(mw1 != 0, "middleware subscription id");

            // Commands: replace semantics and multiple listeners
            my_bot->on_command("start", [&](const message_context& ctx, const std::vector<std::string>& args) {
                ++(*stats)["start"];
                check(std::string(ctx.text()) == "/start", "message_context::text");
                ctx.reply_html("<b>hi</b>", send_options{}.silent());
                ctx.typing();
                ctx.delete_message();
                const auto msg_copy = ctx.message_copy();
                const auto upd_copy = ctx.update_copy();
                check(msg_copy && msg_copy->chat_id() == 42 && upd_copy && upd_copy->update_id == 1,
                    "context copies are valid");
                // Copies outlive the callback
                std::this_thread::sleep_for(1ms);
                check(msg_copy->text_or_empty() == "/start", "message_copy persists");
                ctx.send_mini_app_button("Prompt", "Open App", "https://example.org/app");
                (void) args;
            });
            my_bot->add_command("multi", [&](const message_context&, const std::vector<std::string>&) {
                ++(*stats)["multi1"];
            });
            multi2 = my_bot->add_command("multi", [&](const message_context&, const std::vector<std::string>&) {
                ++(*stats)["multi2"];
            });
            my_bot->on_text([&](const message_context& ctx) {
                ++(*stats)["text"];
                ctx.reply("text: " + ctx.text());
            });
            my_bot->on_message([&](const message_context&) { ++(*stats)["message"]; });

            // Callback routing: exact, prefix, regex and general fallback
            my_bot->on_callback("like", [&](const callback_context& ctx) {
                ++(*stats)["cb_exact"];
                ctx.answer_toast("Liked");
                ctx.edit_text("Edited <b>yes</b>", send_options{}.html());
                check(ctx.data() == "like" && ctx.chat_id() == 42 && ctx.user_id() == 42, "callback context fields");
                check(ctx.message_copy() && ctx.message_copy()->message_id == 10, "callback message_copy");
            });
            my_bot->on_callback_prefix("vote:", [&](const callback_context& ctx) {
                ++(*stats)["cb_prefix"];
                ctx.answer_alert("Alert!");
                ctx.typing();
                (void) ctx.delete_message();
            });
            my_bot->on_callback_regex("^page:([0-9]+)$", [&](const callback_context& ctx) {
                ++(*stats)["cb_regex"];
                ctx.answer(std::move(std::string("Page")));
            });
            my_bot->on_callback_query([&](const callback_context& ctx) {
                ++(*stats)["cb_general"];
                ctx.answer("general:" + ctx.data());
            });

            // Dispatch a sequence on the strand and verify
            updates.clear();
            updates.push_back(update::from_json(json::parse_value(update_message_json(1, 1, "/start"))));
            updates.push_back(update::from_json(json::parse_value(update_message_json(2, 2, "/multi"))));
            updates.push_back(update::from_json(json::parse_value(update_message_json(3, 3, "/blocked"))));
            updates.push_back(update::from_json(json::parse_value(callback_update_json(4, "like"))));
            updates.push_back(update::from_json(json::parse_value(callback_update_json(5, "vote:yes"))));
            updates.push_back(update::from_json(json::parse_value(callback_update_json(6, "page:42"))));
            updates.push_back(update::from_json(json::parse_value(callback_update_json(7, "other"))));
            updates.push_back(update::from_json(json::parse_value(update_message_json(8, 8, "hello"))));
            updates.push_back(update::from_json(json::parse_value(R"({"update_id":9,"message":{"message_id":9,
                "date":1,"chat":{"id":42,"type":"private"}}})")));

            update_index = std::make_shared<std::size_t>(0);
            next_update = std::make_shared<std::function<void()>>();
            *next_update = [&, update_index, next_update] {
                if (*update_index >= updates.size()) {
                    wait_until(fx.io(), [&] {
                        return mock->request_count("sendMessage") >= 3 &&
                            mock->request_count("answerCallbackQuery") >= 4;
                    }, std::chrono::milliseconds(2000), [&](const bool completed) {
                        check(completed, "context API helpers reached the mock");
                        check((*stats)["start"] == 1 && (*stats)["multi1"] == 1 && (*stats)["multi2"] == 1 &&
                              (*stats)["text"] == 1 && (*stats)["cb_exact"] == 1 && (*stats)["cb_prefix"] == 1 &&
                              (*stats)["cb_regex"] == 1 && (*stats)["cb_general"] == 1 && (*stats)["message"] == 1,
                            "handler routing counts");
                        check(order.size() >= 4 && order[0] == "mw1" && order[1] == "mw2" &&
                              std::find(order.begin(), order.end(), "consumed") != order.end(),
                            "middleware order and consumption");
                        const auto sends = mock->recorded("sendMessage");
                        bool found_html = false, found_mini_app = false;
                        for (const auto& record : sends) {
                            if (record.params.get<std::string>("parse_mode", "") == "HTML" &&
                                record.params.get<std::string>("text", "") == "<b>hi</b>")
                                found_html = true;
                            const auto* markup = record.params.find("reply_markup");
                            if (markup && markup->is_object() && markup->contains("inline_keyboard") &&
                                markup->dump().find("https://example.org/app") != std::string::npos)
                                found_mini_app = true;
                        }
                        check(found_html && found_mini_app, "reply_html and send_mini_app_button payloads");
                        const auto answers = mock->recorded("answerCallbackQuery");
                        bool alert = false, toast = false;
                        for (const auto& record : answers) {
                            if (record.params.get<bool>("show_alert", false) &&
                                record.params.get<std::string>("text", "") == "Alert!")
                                alert = true;
                            if (!record.params.get<bool>("show_alert", false) &&
                                record.params.get<std::string>("text", "") == "Liked")
                                toast = true;
                        }
                        check(alert && toast, "answer_toast and answer_alert");
                        check(mock->request_count("editMessageText") == 1, "callback edit_text");
                        check(mock->request_count("sendChatAction") >= 2, "typing helpers");
                        // off()
                        check(my_bot->off(multi2), "off returns true");
                        my_bot->async_dispatch(updates[1], [&] {
                            check((*stats)["multi1"] == 2 && (*stats)["multi2"] == 1, "off removed one listener");
                            fx.finish();
                        });
                    });
                    return;
                }
                my_bot->async_dispatch(updates[(*update_index)++], [&] { (*next_update)(); });
            };
            (*next_update)();
        });
        fx.run();
    }

    // ================================================================= 5. commands/menu helpers and polling clean
    // Command publishing helpers, Mini App menu and start_polling_clean
    void test_commands_and_lifecycle() {
        fixture fx;
        auto mock = testing::mock_bot_api::create(fx.io().get_executor());
        std::string menu_json, commands_json, webhook_delete_params;
        int polling_calls = 0;
        mock->on("deleteWebhook", [&](const testing::mock_bot_api::request_record& record) {
            webhook_delete_params = record.params.dump();
            return json::value(true);
        });
        mock->on("getMe", [](const auto&) {
            return json::value(json::parse_value(
                R"({"id":100,"is_bot":true,"first_name":"Mock","username":"MockBot"})"));
        });
        mock->on("setMyCommands", [&](const testing::mock_bot_api::request_record& record) {
            commands_json = record.params.dump();
            return json::value(true);
        });
        mock->on("setChatMenuButton", [&](const testing::mock_bot_api::request_record& record) {
            menu_json = record.params.dump();
            return json::value(true);
        });
        mock->on("getUpdates", [&](const auto&) {
            ++polling_calls;
            json::array updates;
            if (polling_calls == 1)
                updates.push_back(json::parse_value(update_message_json(5, 1, "/start@MockBot arg")));
            return json::value(std::move(updates));
        });

        std::shared_ptr<bot> my_bot;
        bool command_called = false;
        std::string command_arg;
        mock->start([&](const error_code& ec, const std::uint16_t) {
            check(!ec, "lifecycle mock started");
            my_bot = mock->make_bot(fx.io().get_executor());
            my_bot->on_command("start", "Start the bot",
                [&](const message_context&, const std::vector<std::string>& args) {
                    command_called = true;
                    command_arg = args.empty() ? "" : args.front();
                    my_bot->stop_polling();
                });
            my_bot->add_command("help", [](const message_context&, const std::vector<std::string>&) {},
                "Show help");

            my_bot->set_commands({{"start", "Start"}, {"help", "Help"}});
            my_bot->set_commands_from_handlers("ru", [](const error& err, bool) {
                check(err.ok(), "set_commands_from_handlers callback");
            });
            my_bot->set_mini_app_menu("Open App", "https://example.org/app");

            polling_options polling;
            polling.updates.timeout_seconds = 0;
            my_bot->start_polling_clean(polling, [&](const error& err) {
                check(err.ok(), "start_polling_clean callback");
            });

            wait_until(fx.io(), [&] {
                return command_called && polling_calls >= 1 && mock->request_count("setMyCommands") == 2 &&
                    mock->request_count("setChatMenuButton") == 1 && !my_bot->polling();
            }, std::chrono::milliseconds(2000), [&](const bool completed) {
                check(completed, "clean polling lifecycle finished");
                check(command_called && command_arg == "arg", "command with @MockBot matched after getMe");
                check(!webhook_delete_params.empty() && webhook_delete_params.find("drop_pending_updates") !=
                      std::string::npos, "deleteWebhook(true) called");
                check(menu_json.find("web_app") != std::string::npos &&
                      menu_json.find("https://example.org/app") != std::string::npos, "set_mini_app_menu payload");
                const auto commands = mock->recorded("setMyCommands");
                bool found_handlers_descriptions = false;
                for (const auto& record : commands) {
                    if (record.params.get<std::string>("language_code", "") == "ru" &&
                        record.params.dump().find("Start the bot") != std::string::npos &&
                        record.params.dump().find("Show help") != std::string::npos)
                        found_handlers_descriptions = true;
                }
                check(found_handlers_descriptions, "set_commands_from_handlers descriptions");
                fx.finish();
            });
        });
        fx.run();
    }

    // run_bot() drives io_context and stops on a signal or when no work remains
    void test_run_bot_helper() {
        threaded_mock server;
        int calls = 0;
        server.mock->on("getUpdates", [&](const testing::mock_bot_api::request_record&) {
            ++calls;
            json::array updates;
            if (calls == 1) updates.push_back(json::parse_value(update_message_json(1, 1, "hello")));
            return json::value(std::move(updates));
        });
        server.start();
        check(!server.start_error, "run_bot mock started");
        asio::io_context io;
        auto my_bot = server.mock->make_bot(io.get_executor());
        bool handled = false;
        my_bot->on_text([&](const message_context&) {
            handled = true;
            my_bot->stop_polling();
        });
        polling_options polling;
        polling.updates.timeout_seconds = 0;
        my_bot->start_polling(polling);
        // Empty signal list: run_bot returns when polling has no more work
        run_bot(io, my_bot, {});
        check(handled, "run_bot processed an update and returned after stop_polling");
    }

    // ================================================================= 6. Mini App HTTP guard, CORS, middleware, streaming static
    // Mini App HTTP helpers: with_user guard, CORS, middleware, prefix routes and streaming static files
    void test_mini_app_http() {
        fixture fx;
        const std::string token = "123:MINI_TOKEN";
        const std::string user_json = R"({"id":42,"is_bot":false,"first_name":"Анна","username":"anna"})";
        const auto now_seconds = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const std::string init_data = make_init_data(token, user_json, now_seconds);
        const std::string no_user_init = make_init_data(token, "", now_seconds);
        const auto temp = make_temp_dir("mini_app_http");
        std::string large_content(150000, 'x');
        for (std::size_t i = 0; i < large_content.size(); ++i) large_content[i] = static_cast<char>('a' + i % 26);
        {
            std::ofstream(temp / "large.bin", std::ios::binary) << large_content;
            std::ofstream(temp / "index.html") << "<h1>Home</h1>";
        }

        http_server_options server_options;
        server_options.port = 0;
        server_options.cors_enabled = true;
        auto server = http_server::create(fx.io().get_executor(), server_options);
        std::vector<std::string> middleware_order;
        server->use([&](const http_request&, const http_server::respond_cb&, const std::function<void()>& next) {
            middleware_order.push_back("first");
            next();
        });
        server->use([&](const http_request& request, const http_server::respond_cb& respond,
                        const std::function<void()>& next) {
            middleware_order.push_back("auth");
            if (request.path == "/protected" && !request.header("x-auth")) {
                respond(http_response::json(403, json::object{{"ok", false}, {"description", "Forbidden"}}));
                return;
            }
            next();
        });
        server->add_route("GET", "/public", [](const http_request&, http_server::respond_cb respond) {
            respond(http_response::json(200, json::object{{"ok", true}, {"public", true}}));
        });
        server->add_route("GET", "/protected", [](const http_request&, http_server::respond_cb respond) {
            respond(http_response::json(200, json::object{{"ok", true}, {"protected", true}}));
        });
        server->add_route("GET", "/api/me", mini_app::with_user(token,
            [](const http_request&, const mini_app::init_data& data, http_server::respond_cb respond) {
                json::object body;
                body.set("ok", true).set("user", data.user->to_json()).set("start_param", data.start_param.value_or(""));
                respond(http_response::json(200, body));
            }));
        server->add_route("POST", "/api/echo", mini_app::with_user(token,
            [](const http_request& request, const mini_app::init_data& data, http_server::respond_cb respond) {
                respond(http_response::json(200, json::object{
                    {"ok", true}, {"body", request.body}, {"user_id", data.user->id}}));
            }));
        server->add_route_prefix("GET", "/prefix/", [](const http_request& request, http_server::respond_cb respond) {
            respond(http_response::json(200, json::object{{"ok", true}, {"path", request.path}}));
        });
        mini_app::serve(*server, "/files", temp);

        // A symlink inside the static root pointing outside must not be served
        const auto outside_dir = make_temp_dir("mini_app_outside");
        {
            std::ofstream(outside_dir / "secret.txt") << "secret";
        }
        std::error_code symlink_ec;
        std::filesystem::create_symlink(outside_dir / "secret.txt", temp / "escape-link.txt", symlink_ec);
        const bool symlink_created = !symlink_ec;

        // All objects declared here outlive the asynchronous stages
        std::shared_ptr<http_client> client;
        using stage = std::function<void(std::function<void()>)>;
        std::vector<stage> stages;
        auto runner = std::make_shared<std::function<void(std::size_t)>>();

        server->async_start([&](const error_code& ec, const std::uint16_t port) {
            check(!ec && port != 0, "mini app http server started");
            http_client_options options;
            options.base_url = "http://127.0.0.1:" + std::to_string(port);
            options.request_timeout = std::chrono::seconds(5);
            client = http_client::create(fx.io().get_executor(), options);

            auto add_stage = [&](std::string method, std::string path, std::string init, std::string body,
                                 std::map<std::string, std::string> headers,
                                 std::function<void(const http_client_response&, const std::function<void()>&)> verify) {
                stages.push_back([&, client, method = std::move(method), path = std::move(path),
                                    init = std::move(init), body = std::move(body), headers = std::move(headers),
                                    verify = std::move(verify)](std::function<void()> done) mutable {
                    http_client_request request;
                    request.method = std::move(method);
                    request.path = std::move(path);
                    request.body = std::move(body);
                    if (!init.empty()) request.headers["X-Telegram-Init-Data"] = std::move(init);
                    for (auto& [name, value] : headers) request.headers[name] = std::move(value);
                    if (!request.body.empty()) request.content_type = "application/json";
                    client->async_request(std::move(request),
                        [verify = std::move(verify), done = std::move(done)](
                            const error_code& req_ec, const http_client_response& response) {
                            verify(req_ec ? http_client_response {0, req_ec.message(), {}} : response, done);
                        });
                });
            };

            add_stage("GET", "/public", "", "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 200, "public route");
                check(r.headers.contains("access-control-allow-origin") &&
                      r.headers.at("access-control-allow-origin") == "*", "CORS header on response");
                done();
            });
            add_stage("OPTIONS", "/api/me", "", "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 204, "CORS preflight 204");
                done();
            });
            add_stage("GET", "/api/me", "", "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 401 && r.body.find("Invalid initData") != std::string::npos,
                    "missing initData -> 401");
                done();
            });
            add_stage("GET", "/api/me", init_data, "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 200, "valid initData -> 200");
                try {
                    const auto doc = json::parse(r.body);
                    const auto* user = doc.find_value("user");
                    check(doc.get<bool>("ok", false) && user && user->get<std::int64_t>("id", 0) == 42 &&
                          doc.get<std::string>("start_param", "") == "promo",
                        "guarded route parsed user and start_param");
                } catch (const std::exception& exception) {
                    check(false, std::string("guarded response: ") + exception.what());
                }
                done();
            });
            add_stage("GET", "/api/me", no_user_init, "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 401 && r.body.find("no user") != std::string::npos,
                    "initData without user -> 401");
                done();
            });
            add_stage("GET", "/api/me", init_data + "&extra=1", "", {},
                [&](const http_client_response& r, const auto& done) {
                    check(r.status == 401, "tampered initData -> 401");
                    done();
                });
            add_stage("POST", "/api/echo", init_data, R"({"hello":1})", {},
                [&](const http_client_response& r, const auto& done) {
                    check(r.status == 200 && r.body.find(R"("user_id":42)") != std::string::npos,
                        "POST guarded route");
                    done();
                });
            add_stage("GET", "/protected", "", "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 403, "middleware rejects");
                done();
            });
            add_stage("GET", "/protected", "", "", {{"X-Auth", "yes"}},
                [&](const http_client_response& r, const auto& done) {
                    check(r.status == 200, "middleware passes with header");
                    done();
                });
            add_stage("GET", "/prefix/anything", "", "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 200 && r.body.find("/prefix/anything") != std::string::npos, "prefix route");
                done();
            });
            add_stage("GET", "/files/large.bin", "", "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 200 && r.body == large_content, "streamed static file");
                check(r.headers.contains("content-length") && r.headers.at("content-length") == "150000",
                    "static content-length header");
                done();
            });
            add_stage("GET", "/files/%2e%2e/escape", "", "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 403 || r.status == 404, "static traversal rejected");
                done();
            });
            add_stage("GET", "/files/file%00.txt", "", "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 400, "static NUL byte in path rejected");
                done();
            });
            if (symlink_created) {
                add_stage("GET", "/files/escape-link.txt", "", "", {},
                    [&](const http_client_response& r, const auto& done) {
                        check(r.status == 403 && r.body.find("secret") == std::string::npos,
                            "static symlink escape rejected");
                        done();
                    });
            }
            add_stage("GET", "/public", "", "", {}, [&](const http_client_response& r, const auto& done) {
                check(r.status == 200, "server middleware chain still works");
                check(!middleware_order.empty() && middleware_order[0] == "first", "server middleware ran");
                done();
            });

            *runner = [&](const std::size_t index) {
                if (index >= stages.size()) {
                    fx.finish();
                    return;
                }
                stages[index]([&, index] { (*runner)(index + 1); });
            };
            (*runner)(0);
        });
        fx.run();
        std::error_code ignored;
        std::filesystem::remove_all(temp, ignored);
        std::filesystem::remove_all(outside_dir, ignored);
    }

    // ================================================================= 7. awaitable (C++20 coroutines)
    // C++20 coroutine adapter: co_await calls, typed results and error_exception
    void test_awaitable() {
        fixture fx;
        auto mock = testing::mock_bot_api::create(fx.io().get_executor());
        mock->on("getMe", [](const auto&) {
            return json::value(json::parse_value(
                R"({"id":100,"is_bot":true,"first_name":"Bot","username":"mock_bot"})"));
        });
        mock->on("sendMessage", [](const auto&) { return message_result("async hello", 31); });
        mock->on("deleteMessage", [](const auto&) { return json::value(true); });
        mock->on_error("failMethod", 400, "Bad Request: nope");

        mock->start([&](const error_code& ec, const std::uint16_t) {
            check(!ec, "awaitable mock started");
            auto tg = mock->make_api(fx.io().get_executor());
            awaitable::spawn(fx.io().get_executor(),
                [&, tg]() -> asio::awaitable<void> {
                    const awaitable::api client(tg);
                    const user me = co_await client.get_me();
                    check(me.id == 100 && me.username == "mock_bot", "awaitable get_me");
                    const message sent = co_await client.send_message(chat_id(42), "Hi",
                        send_options{}.html().silent());
                    check(sent.message_id == 31 && sent.text == "async hello", "awaitable send_message");
                    const bool deleted = co_await client.delete_message(chat_id(42), 10);
                    check(deleted, "awaitable delete_message");
                    bool thrown = false;
                    try {
                        (void) co_await client.call("failMethod", {});
                    } catch (const error_exception& exception) {
                        thrown = exception.api_code() == 400;
                    }
                    check(thrown, "awaitable throws error_exception");
                    const auto records = mock->recorded("sendMessage");
                    check(!records.empty() && records.back().params.get<std::string>("parse_mode", "") == "HTML" &&
                          records.back().params.get<bool>("disable_notification", false),
                        "awaitable send_message options");
                    fx.finish();
                },
                [&](const std::exception_ptr& error_ptr) {
                    if (error_ptr) {
                        try {
                            std::rethrow_exception(error_ptr);
                        } catch (const std::exception& exception) {
                            check(false, std::string("awaitable coroutine threw: ") + exception.what());
                        }
                    }
                    fx.finish();
                });
        });
        fx.run();
    }

    // ================================================================= 8. sync adapter (blocking API)
    // Blocking adapter: sync::api calls, timeout, error_exception, deadlock guard and sync::bot run/stop
    void test_sync() {
        threaded_mock server;
        server.mock->on("getMe", [](const auto&) {
            return json::value(json::parse_value(
                R"({"id":100,"is_bot":true,"first_name":"Bot","username":"sync_bot"})"));
        });
        server.mock->on("sendMessage", [&](const testing::mock_bot_api::request_record& record) {
            return message_result(record.params.get<std::string>("text", ""), 41);
        });
        server.mock->on("deleteMessage", [](const auto&) { return json::value(true); });
        server.mock->on("getUpdates", [&](const auto&) {
            json::array updates;
            static int calls = 0;
            if (++calls == 1) updates.push_back(json::parse_value(update_message_json(1, 1, "/test")));
            return json::value(std::move(updates));
        });
        server.mock->on("setMyCommands", [](const auto&) { return json::value(true); });
        server.mock->on("setChatMenuButton", [](const auto&) { return json::value(true); });
        server.mock->on_error("failMethod", 401, "Unauthorized");
        server.mock->on("slowMethod", [](const auto&) {
            std::this_thread::sleep_for(150ms);
            return json::value(true);
        });
        server.start();
        check(!server.start_error && server.port != 0, "threaded mock started");

        // sync::api standalone
        sync::api client(server.mock->token(), server.mock->client_options());
        const user me = client.get_me();
        check(me.id == 100 && me.username == "sync_bot", "sync get_me");
        send_message_args args;
        args.chat_id = chat_id(42);
        args.text = "sync hello";
        const message sent = client.send_message(args);
        check(sent.message_id == 41 && sent.text == "sync hello", "sync send_message(args)");
        check(client.delete_message(chat_id(42), 10), "sync delete_message");
        check(client.set_my_commands({{"start", "Start"}}), "sync set_my_commands");
        check(client.set_mini_app_menu("App", "https://example.org/app"), "sync set_mini_app_menu");
        bool api_thrown = false;
        try {
            (void) client.call("failMethod", {});
        } catch (const error_exception& exception) {
            api_thrown = exception.api_code() == 401;
        }
        check(api_thrown, "sync throws error_exception with api_code");
        client.set_timeout(25ms);
        bool timeout_thrown = false;
        try {
            (void) client.call("slowMethod", {});
        } catch (const error_exception& exception) {
            timeout_thrown = exception.code() == make_error_code(errc::request_timeout);
        }
        check(timeout_thrown, "sync timeout");
        client.set_timeout(std::chrono::milliseconds::zero());

        // sync::bot: handlers use async context helpers; blocking api from handler is refused instead of deadlocking
        sync::bot blocking_bot(server.mock->token(), server.mock->client_options());
        std::atomic<bool> handler_called {false};
        std::atomic<bool> deadlock_guard {false};
        blocking_bot.on_command("test", [&](const message_context& ctx, const std::vector<std::string>&) {
            try {
                (void) blocking_bot.api().get_me();
            } catch (const std::logic_error&) {
                deadlock_guard = true;
            }
            ctx.reply("from handler");
            handler_called = true;
        });
        polling_options polling;
        polling.updates.timeout_seconds = 0;
        blocking_bot.start_polling(polling);
        for (int i = 0; i < 200 && !(handler_called && deadlock_guard); ++i)
            std::this_thread::sleep_for(10ms);
        check(handler_called.load(), "sync::bot handler called");
        check(deadlock_guard.load(), "sync::bot refuses blocking call from io thread");
        // stop() from another thread wakes run()
        std::thread stopper([&] {
            std::this_thread::sleep_for(50ms);
            blocking_bot.stop();
        });
        blocking_bot.run({});
        stopper.join();
        check(true, "sync::bot run/stop returned");
        blocking_bot.stop_polling();
        // wait for the reply sent by the handler
        for (int i = 0; i < 100; ++i) {
            bool found = false;
            for (const auto& record : server.mock->recorded("sendMessage")) {
                if (record.params.get<std::string>("text", "") == "from handler") found = true;
            }
            if (found) break;
            std::this_thread::sleep_for(10ms);
        }
        bool found_reply = false;
        for (const auto& record : server.mock->recorded("sendMessage")) {
            if (record.params.get<std::string>("text", "") == "from handler") found_reply = true;
        }
        check(found_reply, "sync::bot handler reply reached the mock");
    }

    // ================================================================= 9. dialogs, l10n in context
    // dialog_manager one-shot answers (commands bypass), TTL expiry, l10n catalog and user_cache
    void test_dialogs_and_l10n() {
        fixture fx;
        auto mock = testing::mock_bot_api::create(fx.io().get_executor());
        std::shared_ptr<bot> my_bot;
        std::shared_ptr<dialog_manager> dialogs;
        std::string captured_name;
        int other_texts = 0;
        l10n::catalog catalog("en");
        std::string translated;
        auto send_update = std::make_shared<std::function<void(update, std::function<void()>)>>();
        mock->on("sendMessage", [&](const testing::mock_bot_api::request_record& record) {
            return message_result(record.params.get<std::string>("text", ""), 50);
        });
        mock->start([&](const error_code& ec, const std::uint16_t) {
            check(!ec, "dialog mock started");
            my_bot = mock->make_bot(fx.io().get_executor());
            dialogs = dialog_manager::create();
            dialogs->attach(my_bot);

            my_bot->on_command("form", [&](const message_context& ctx, const std::vector<std::string>&) {
                dialogs->ask(ctx, "Введите имя:", [&](const message_context& answer) {
                    captured_name = answer.text();
                });
            });
            my_bot->on_command("cancel", [&](const message_context&, const std::vector<std::string>&) {
                dialogs->cancel(42);
            });
            my_bot->on_text([&](const message_context&) { ++other_texts; });

            catalog.add("en", "welcome", "Hello, {name}!").add("ru", "welcome", "Привет, {name}!");
            my_bot->on_command("hello", [&](const message_context& ctx, const std::vector<std::string>&) {
                translated = ctx.tr(catalog, "welcome", {{"name", "Анна"}});
            });

            *send_update = [&](update upd, std::function<void()> done) {
                my_bot->async_dispatch(std::move(upd), std::move(done));
            };

            (*send_update)(update::from_json(json::parse_value(update_message_json(1, 1, "/form"))), [&, send_update] {
                check(dialogs->waiting(42) && dialogs->size() == 1, "dialog waiting after ask");
                (*send_update)(update::from_json(json::parse_value(update_message_json(2, 2, "Анна"))),
                    [&, send_update] {
                        check(captured_name == "Анна" && !dialogs->waiting(42), "dialog consumed the answer");
                        check(other_texts == 0, "dialog swallowed the message from on_text");
                        // Commands are not swallowed by an active dialog
                        (*send_update)(update::from_json(json::parse_value(update_message_json(3, 3, "/form"))),
                            [&, send_update] {
                                (*send_update)(update::from_json(json::parse_value(update_message_json(4, 4, "/hello"))),
                                    [&, send_update] {
                                        check(dialogs->waiting(42), "command did not cancel the dialog");
                                        check(translated == "Привет, Анна!", "l10n in context");
                                        (*send_update)(update::from_json(json::parse_value(
                                                        update_message_json(5, 5, "Борис"))),
                                            [&, send_update] {
                                                check(captured_name == "Борис" && !dialogs->waiting(42),
                                                    "dialog answer after command");
                                                // TTL expiry
                                                dialogs->ask(42, "", [&](const message_context&) {
                                                    captured_name = "unexpected";
                                                }, std::chrono::milliseconds(20));
                                                check(dialogs->waiting(42), "short dialog waiting");
                                                std::this_thread::sleep_for(40ms);
                                                check(!dialogs->waiting(42), "dialog expired");
                                                const int before = other_texts;
                                                (*send_update)(update::from_json(json::parse_value(
                                                                update_message_json(6, 6, "Поздно"))),
                                                    [&, send_update, before] {
                                                        check(other_texts == before + 1 &&
                                                              captured_name == "Борис",
                                                            "expired dialog passed to on_text");
                                                        wait_until(fx.io(), [&] {
                                                            return mock->request_count("sendMessage") >= 1;
                                                        }, std::chrono::milliseconds(2000), [&](const bool ok) {
                                                            check(ok, "dialog prompt sent");
                                                            fx.finish();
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

    // Generated methods: an optional bool set to false must be sent explicitly (sendPoll is_anonymous defaults to true)
    void test_generated_optional_bool() {
        fixture fx;
        auto mock = testing::mock_bot_api::create(fx.io().get_executor());
        std::shared_ptr<json::value> last_params = std::make_shared<json::value>(json::value::empty_object());
        mock->on("sendPoll", [&, last_params](const testing::mock_bot_api::request_record& record) {
            *last_params = record.params;
            return json::value(true);
        });
        mock->start([&](const error_code& ec, const std::uint16_t) {
            check(!ec, "generated bool: mock started");
            auto tg = mock->make_api(fx.io().get_executor());
            generated::send_poll_args poll;
            poll.chat_id = chat_id(42);
            poll.question = "Q?";
            poll.options = {"A", "B"};
            poll.is_anonymous = false;
            generated::send_poll(tg, poll, [&, tg](const error& err, const json::value&) {
                check(err.ok(), "generated bool: call succeeded");
                check(last_params->contains("is_anonymous") &&
                      !last_params->get<bool>("is_anonymous", true),
                    "generated bool: explicit false is sent");
                fx.finish();
            });
        });
        fx.run();
    }

    // ================================================================= 10. mock harness itself
    // Public testing::mock_bot_api: recorded requests, on/on_error/on_http/on_file handlers
    void test_mock_harness() {
        fixture fx;
        auto mock = testing::mock_bot_api::create(fx.io().get_executor(), "CUSTOM:TOKEN");
        mock->on("echoMethod", [](const testing::mock_bot_api::request_record& record) {
            return record.params;
        });
        mock->on_error("deniedMethod", 403, "Forbidden");
        mock->start([&](const error_code& ec, const std::uint16_t port) {
            check(!ec && port != 0 && mock->port() == port, "mock starts on ephemeral port");
            check(mock->base_url() == "http://127.0.0.1:" + std::to_string(port), "mock base_url");
            auto tg = mock->make_api(fx.io().get_executor());
            tg->async_call("echoMethod", json::object{{"x", 1}},
                [&, tg](const error& err, const json::value& result) {
                    check(err.ok() && result.is_object() && result.get<int>("x", 0) == 1, "mock echo method");
                    tg->async_call("deniedMethod", {}, [&, tg](const error& denied, const json::value&) {
                        check(denied.code == make_error_code(errc::api_error) && denied.api_code == 403,
                            "mock error method");
                        tg->async_call("unknownMethod", {}, [&, tg](const error& unknown, const json::value&) {
                            check(unknown.api_code == 404, "mock unknown method -> 404");
                            const auto records = mock->recorded();
                            check(records.size() == 3 && records[0].method == "echoMethod" &&
                                  records[0].params.get<int>("x", 0) == 1 && records[1].method == "deniedMethod",
                                "mock records requests");
                            check(mock->request_count("echoMethod") == 1 &&
                                  mock->recorded("unknownMethod").size() == 1, "mock request counts");
                            mock->clear_records();
                            check(mock->recorded().empty(), "mock clear_records");
                            fx.finish();
                        });
                    });
                });
        });
        fx.run();
    }

} // namespace

int main() {
    test_synchronous_helpers();
    test_api_args_and_methods();
    test_api_files_and_downloads();
    test_media_group_upload();
    test_router_and_contexts();
    test_commands_and_lifecycle();
    test_run_bot_helper();
    test_mini_app_http();
    test_awaitable();
    test_sync();
    test_dialogs_and_l10n();
    test_generated_optional_bool();
    test_mock_harness();

    if (failures == 0) std::cout << "all telegram extras tests passed\n";
    else std::cout << failures << " telegram extras test(s) failed\n";
    return failures == 0 ? 0 : 1;
}
