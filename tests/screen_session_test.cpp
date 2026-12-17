// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Tests of screen_session_manager: ephemeral live menu, serialized per-chat actor, coalescing, reset, ordering and
// error reporting. Everything runs on loopback with the in-process mock Bot API.

#include <ashprenger/telegram.hpp>
#include <ashprenger/telegram/screen_session.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>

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

    // Calls done(true) when predicate becomes true, done(false) after timeout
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
                timer.expires_after(10ms);
                timer.async_wait([self](const error_code& ec) {
                    if (!ec) self->poll(self);
                });
            }
        };
        auto s = std::make_shared<state>(io, timeout, predicate, std::move(done));
        s->poll(s);
    }

    // Mock that answers sendMessage with monotonically increasing message ids and deleteMessage with true
    struct mock_env {
        std::shared_ptr<testing::mock_bot_api> mock;
        std::shared_ptr<screen_session_manager> ui;
        std::mutex mutex;
        std::int64_t next_id {100};
        std::atomic<int> errors {0};
        std::string last_error;

        void setup(asio::io_context& io, screen_session_options options = {}) {
            mock = testing::mock_bot_api::create(io.get_executor());
            mock->on("sendMessage", [this](const testing::mock_bot_api::request_record&) {
                std::lock_guard lock(mutex);
                const std::int64_t id = next_id++;
                json::object msg;
                msg.set("message_id", id).set("date", 0)
                    .set("chat", json::object{{"id", 1}, {"type", "private"}});
                return json::value(msg);
            });
            mock->on("deleteMessage", [](const testing::mock_bot_api::request_record&) {
                return json::value(true);
            });
            options.on_error = [this](const error& err) {
                ++errors;
                std::lock_guard lock(mutex);
                last_error = err.message();
            };
            if (!options.replace_delay.count()) options.replace_delay = 20ms;
            // create ui after mock starts in tests
            pending_options = options;
        }

        screen_session_options pending_options;

        void create_ui(asio::io_context& io) {
            ui = screen_session_manager::create(io.get_executor(), mock->make_api(io.get_executor()),
                pending_options);
        }

        std::vector<testing::mock_bot_api::request_record> records() const { return mock->recorded(); }
    };

    screen make_screen(const std::string& title, const std::string& key) {
        screen view;
        view.title = title;
        view.add_row({screen_button::callback(key, "Label " + key)});
        return view;
    }

    // ---------------------------------------------------------------- tests
    void test_initial_screen_and_replacement() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 5ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "initial: mock started");
            env.create_ui(fx.io());
            env.ui->show_menu(42, make_screen("First", "one"));
            wait_until(fx.io(), [&] { return env.ui->live_message_id(42).has_value(); }, 2000ms, [&](bool ok) {
                check(ok, "initial: screen sent");
                check(env.ui->live_message_id(42).has_value() &&
                      *env.ui->live_message_id(42) == 100, "initial: live id stored");
                const auto sends = env.mock->recorded("sendMessage");
                check(sends.size() == 1 && sends[0].params.get<std::int64_t>("chat_id", 0) == 42,
                    "initial: chat id");
                check(sends[0].params.get<std::string>("text", "") == "First", "initial: title");
                check(env.mock->request_count("deleteMessage") == 0, "initial: nothing deleted");

                env.ui->show_menu(42, make_screen("Second", "two"));
                wait_until(fx.io(), [&] { return env.ui->live_message_id(42) == std::optional<std::int64_t>(101); },
                    2000ms, [&](bool ok) {
                        check(ok, "replace: new screen sent");
                        const auto all = env.mock->recorded();
                        check(all.size() == 3 && all[0].method == "sendMessage" && all[1].method == "deleteMessage" &&
                              all[2].method == "sendMessage", "replace: delete then send order");
                        check(all[1].params.get<std::int64_t>("message_id", 0) == 100,
                            "replace: old menu deleted");
                        check(all[2].params.get<std::string>("text", "") == "Second", "replace: new title");
                        check(*env.ui->live_message_id(42) == 101, "replace: live id updated");
                        env.ui->stop();
                        env.mock->stop();
                        fx.finish();
                    });
            });
        });
        fx.run();
    }

    void test_keyboard_and_keys() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 0ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "keyboard: mock started");
            env.create_ui(fx.io());
            screen view;
            view.title = "Menu";
            view.add_row({screen_button::callback("__help__", "Help"), screen_button::callback("back", "Back")});
            env.ui->show_menu(1, view);
            wait_until(fx.io(), [&] { return env.mock->request_count("sendMessage") == 1; }, 2000ms, [&](bool ok) {
                check(ok, "keyboard: sent");
                const auto sends = env.mock->recorded("sendMessage");
                const auto* markup = sends[0].params.find("reply_markup");
                check(markup != nullptr && markup->is_object(), "keyboard: reply_markup present");
                const auto* rows = markup ? markup->find("inline_keyboard") : nullptr;
                check(rows && rows->is_array() && rows->as_array().size() == 1, "keyboard: one row");
                if (rows && rows->is_array() && !rows->as_array().empty()) {
                    const auto& row = rows->as_array().front();
                    const auto& first = row.as_array().front();
                    const auto& second = row.as_array().back();
                    check(first.get<std::string>("text", "") == "Help" &&
                          first.get<std::string>("callback_data", "") == "__help__",
                        "keyboard: key stays stable while text is localised");
                    check(second.get<std::string>("callback_data", "") == "back", "keyboard: back key");
                }
                // empty screen => no keyboard, even when the caller supplies a stale reply_markup
                screen_show_options prompt_options;
                prompt_options.message.reply_markup = json::value("stale markup");
                env.ui->show_menu(1, screen{"Enter value", {}}, prompt_options);
                wait_until(fx.io(), [&] { return env.mock->request_count("sendMessage") == 2; }, 2000ms,
                    [&](bool ok) {
                        check(ok, "keyboard: prompt sent");
                        const auto second = env.mock->recorded("sendMessage")[1];
                        const auto* prompt_markup = second.params.find("reply_markup");
                        check(prompt_markup == nullptr, "keyboard: empty screen has no reply_markup");
                        bool threw = false;
                        try {
                            env.ui->show_menu(1, make_screen("Bad", std::string(65, 'x')));
                        } catch (const std::invalid_argument&) {
                            threw = true;
                        }
                        check(threw, "keyboard: invalid callback data rejected");
                        env.ui->stop();
                        env.mock->stop();
                        fx.finish();
                    });
            });
        });
        fx.run();
    }

    void test_coalescing_and_stale_render() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 80ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "coalesce: mock started");
            env.create_ui(fx.io());
            env.ui->show_menu(7, make_screen("One", "a"));
            env.ui->show_menu(7, make_screen("Two", "b"));
            env.ui->show_menu(7, make_screen("Three", "c"));
            wait_until(fx.io(), [&] { return env.mock->request_count("sendMessage") >= 1; }, 500ms, [&](bool) {
                // check right away: no stale "One"/"Two" should have been sent
                const auto early = env.mock->recorded("sendMessage");
                check(early.empty() || early.front().params.get<std::string>("text", "") == "Three",
                    "coalesce: only latest screen is sent");
                wait_until(fx.io(), [&] { return !env.mock->recorded("sendMessage").empty(); }, 2000ms,
                    [&](bool ok) {
                        check(ok, "coalesce: latest screen sent");
                        const auto sends = env.mock->recorded("sendMessage");
                        check(sends.size() == 1, "coalesce: exactly one send");
                        check(sends[0].params.get<std::string>("text", "") == "Three", "coalesce: title Three");
                        env.ui->stop();
                        env.mock->stop();
                        fx.finish();
                    });
            });
        });
        fx.run();
    }

    void test_order_of_text_and_menu_operations() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 0ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "order: mock started");
            env.create_ui(fx.io());
            env.ui->show_menu(9, make_screen("Menu 1", "a"));
            wait_until(fx.io(), [&] { return env.mock->request_count("sendMessage") == 1; }, 2000ms, [&](bool ok) {
                check(ok, "order: first menu sent");
                env.mock->clear_records();
                // One action: delete old menu, send two text messages, show new menu
                env.ui->delete_menu(9);
                env.ui->send_message(9, "line 1");
                env.ui->send_message(9, "line 2");
                env.ui->show_menu(9, make_screen("Menu 2", "b"));
                wait_until(fx.io(), [&] { return env.mock->request_count("sendMessage") == 3; }, 2000ms,
                    [&](bool ok) {
                        check(ok, "order: all messages sent");
                        const auto all = env.mock->recorded();
                        check(all.size() == 4 && all[0].method == "deleteMessage" &&
                              all[1].method == "sendMessage" && all[2].method == "sendMessage" &&
                              all[3].method == "sendMessage", "order: delete, text, text, menu");
                        check(all[1].params.get<std::string>("text", "") == "line 1" &&
                              all[2].params.get<std::string>("text", "") == "line 2" &&
                              all[3].params.get<std::string>("text", "") == "Menu 2", "order: contents");
                        check(all[0].params.get<std::int64_t>("message_id", 0) == 100,
                            "order: old menu message id deleted");
                        env.ui->stop();
                        env.mock->stop();
                        fx.finish();
                    });
            });
        });
        fx.run();
    }

    void test_chats_are_independent() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 0ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "chats: mock started");
            env.create_ui(fx.io());
            screen_show_options slow;
            slow.replace_delay = 120ms;
            env.ui->show_menu(1, make_screen("Slow", "s"), slow);
            env.ui->show_menu(2, make_screen("Fast", "f"));
            wait_until(fx.io(), [&] { return env.mock->request_count("sendMessage") >= 1; }, 60ms, [&](bool) {
                const auto sends = env.mock->recorded("sendMessage");
                check(!sends.empty() && sends.front().params.get<std::int64_t>("chat_id", 0) == 2,
                    "chats: fast chat is not blocked by slow chat");
                wait_until(fx.io(), [&] { return env.mock->request_count("sendMessage") == 2; }, 2000ms,
                    [&](bool ok) {
                        check(ok, "chats: both screens sent");
                        const auto all = env.mock->recorded("sendMessage");
                        bool saw1 = false, saw2 = false;
                        for (const auto& rec : all) {
                            if (rec.params.get<std::int64_t>("chat_id", 0) == 1) saw1 = true;
                            if (rec.params.get<std::int64_t>("chat_id", 0) == 2) saw2 = true;
                        }
                        check(saw1 && saw2, "chats: ids");
                        env.ui->stop();
                        env.mock->stop();
                        fx.finish();
                    });
            });
        });
        fx.run();
    }

    void test_reset_cancels_pending_render() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 150ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "reset: mock started");
            env.create_ui(fx.io());
            env.ui->show_menu(5, make_screen("Pending", "p"));
            env.ui->reset(5);
            wait_until(fx.io(), [&] { return false; }, 300ms, [&](bool) {
                check(env.mock->request_count("sendMessage") == 0,
                    "reset: pending screen was not sent after reset");
                check(env.mock->request_count("deleteMessage") == 0,
                    "reset: no live menu to delete yet");
                env.mock->clear_records();
                screen_show_options immediate;
                immediate.replace_delay = 0ms;
                env.ui->show_menu(5, make_screen("After reset", "r"), immediate);
                wait_until(fx.io(), [&] { return env.mock->request_count("sendMessage") == 1; }, 2000ms,
                    [&](bool ok) {
                        check(ok, "reset: new screen after reset sent");
                        const auto sends = env.mock->recorded("sendMessage");
                        check(sends.size() == 1 &&
                              sends[0].params.get<std::string>("text", "") == "After reset",
                            "reset: only new screen sent");
                        env.ui->stop();
                        env.mock->stop();
                        fx.finish();
                    });
            });
        });
        fx.run();
    }

    void test_errors_reported_and_deletes_ignored() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 0ms;
        env.mock->on("sendMessage", [](const testing::mock_bot_api::request_record&) {
            return json::value(json::object{});
        });
        env.mock->on_error("sendMessage", 400, "Bad Request: chat not found");
        env.mock->on_error("deleteMessage", 400, "Bad Request: message to delete not found");
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "errors: mock started");
            env.create_ui(fx.io());
            env.ui->show_menu(3, make_screen("Will fail", "x"));
            wait_until(fx.io(), [&] { return env.errors.load() >= 1; }, 2000ms, [&](bool ok) {
                check(ok, "errors: send error reported");
                {
                    std::lock_guard lock(env.mutex);
                    check(env.last_error.find("chat not found") != std::string::npos,
                        "errors: description kept");
                }
                env.ui->delete_message(3, 55);
                auto callback_called = std::make_shared<std::atomic<bool>>(false);
                wait_until(fx.io(), [&] { return env.mock->request_count("deleteMessage") >= 1; }, 2000ms,
                    [&, callback_called](bool ok) {
                        check(ok, "errors: delete sent");
                        check(env.errors.load() == 1, "errors: delete errors are ignored");
                        // send_message callback receives the error instead of on_error
                        env.ui->send_message(3, "hello", send_options{}, [callback_called](const error& err, const message&) {
                            *callback_called = true;
                            check(!err.ok() && err.api_code == 400, "errors: callback gets the api error");
                        });
                        wait_until(fx.io(), [callback_called] { return callback_called->load(); }, 2000ms, [&](bool ok) {
                            check(ok, "errors: callback invoked");
                            env.ui->stop();
                            env.mock->stop();
                            fx.finish();
                        });
                    });
            });
        });
        fx.run();
    }

    void test_stop_drops_queue() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 100ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "stop: mock started");
            env.create_ui(fx.io());
            env.ui->show_menu(8, make_screen("Never", "n"));
            auto callback_called = std::make_shared<std::atomic<bool>>(false);
            env.ui->send_message(8, "never", send_options{}, [callback_called](const error& err, const message&) {
                *callback_called = true;
                check(err.code == boost::asio::error::operation_aborted, "stop: queued callback aborted");
            });
            env.ui->stop();
            wait_until(fx.io(), [&] { return false; }, 250ms, [&, callback_called](bool) {
                check(env.mock->request_count("sendMessage") == 0, "stop: pending screen dropped");
                check(callback_called->load(), "stop: queued callback notified with cancellation");
                env.mock->stop();
                fx.finish();
            });
        });
        fx.run();
    }

    void test_reset_cancels_queued_callback() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 150ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "reset callback: mock started");
            env.create_ui(fx.io());
            auto callback_called = std::make_shared<std::atomic<bool>>(false);
            env.ui->show_menu(20, make_screen("Slow", "s"));
            env.ui->send_message(20, "pending", send_options{}, [callback_called](const error& err, const message&) {
                *callback_called = true;
                check(err.code == boost::asio::error::operation_aborted, "reset callback: operation_aborted code");
                check(err.description.find("reset") != std::string::npos, "reset callback: reason mentions reset");
            });
            env.ui->reset(20);
            wait_until(fx.io(), [callback_called] { return callback_called->load(); }, 2000ms, [&](bool ok) {
                check(ok, "reset callback: invoked");
                wait_until(fx.io(), [&] { return false; }, 250ms, [&](bool) {
                    check(env.mock->request_count("sendMessage") == 0, "reset callback: queued messages dropped");
                    env.ui->stop();
                    env.mock->stop();
                    fx.finish();
                });
            });
        });
        fx.run();
    }

    void test_new_show_wakes_stale_delay() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 400ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "delay: mock started");
            env.create_ui(fx.io());
            const auto started = std::chrono::steady_clock::now();
            env.ui->show_menu(11, make_screen("Slow", "a"));
            auto timer = std::make_shared<asio::steady_timer>(fx.io());
            timer->expires_after(30ms);
            timer->async_wait([&, timer](const error_code& timer_ec) {
                if (timer_ec) return;
                screen_show_options fast;
                fast.replace_delay = 20ms;
                env.ui->show_menu(11, make_screen("Fast", "b"), fast);
            });
            wait_until(fx.io(), [&] { return env.mock->request_count("sendMessage") >= 1; }, 2000ms,
                [&, started](bool ok) {
                    check(ok, "delay: newest screen sent");
                    const auto elapsed =
                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started)
                            .count();
                    check(elapsed < 250, "delay: stale render woke immediately instead of waiting its delay");
                    const auto sends = env.mock->recorded("sendMessage");
                    check(sends.size() == 1 && sends[0].params.get<std::string>("text", "") == "Fast",
                        "delay: only the newest screen sent");
                    env.ui->stop();
                    env.mock->stop();
                    fx.finish();
                });
        });
        fx.run();
    }

    void test_forget_orders_reopen() {
        fixture fx;
        mock_env env;
        env.setup(fx.io());
        env.pending_options.replace_delay = 0ms;
        env.mock->start([&](const error_code& ec, std::uint16_t) {
            check(!ec, "forget: mock started");
            env.create_ui(fx.io());
            env.ui->show_menu(77, make_screen("First", "a"));
            wait_until(fx.io(), [&] { return env.ui->live_message_id(77) == std::optional<std::int64_t>(100); },
                2000ms, [&](bool ok) {
                    check(ok, "forget: first menu live");
                    env.mock->clear_records();
                    env.ui->forget(77);
                    env.ui->show_menu(77, make_screen("After forget", "b"));
                    wait_until(fx.io(), [&] { return env.ui->live_message_id(77) == std::optional<std::int64_t>(101); },
                        2000ms, [&](bool reopened) {
                            check(reopened, "forget: fresh state got the new menu");
                            const auto all = env.mock->recorded();
                            check(all.size() == 2 && all[0].method == "deleteMessage" &&
                                  all[0].params.get<std::int64_t>("message_id", 0) == 100 &&
                                  all[1].method == "sendMessage" &&
                                  all[1].params.get<std::string>("text", "") == "After forget",
                                "forget: old menu deleted before the fresh render");
                            env.ui->stop();
                            env.mock->stop();
                            fx.finish();
                        });
                });
        });
        fx.run();
    }

} // namespace

int main() {
    test_initial_screen_and_replacement();
    test_keyboard_and_keys();
    test_coalescing_and_stale_render();
    test_order_of_text_and_menu_operations();
    test_chats_are_independent();
    test_reset_cancels_pending_render();
    test_errors_reported_and_deletes_ignored();
    test_stop_drops_queue();
    test_reset_cancels_queued_callback();
    test_new_show_wakes_stale_delay();
    test_forget_orders_reopen();

    if (failures == 0) std::cout << "all screen session tests passed\n";
    else std::cout << failures << " screen session test(s) failed\n";
    return failures == 0 ? 0 : 1;
}
