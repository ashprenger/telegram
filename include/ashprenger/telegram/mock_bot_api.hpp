// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Public test helper: an in-process Telegram Bot API mock server on the loopback interface.
//
// It serves POST /bot<token>/<method> on http://127.0.0.1:<port>, records every request and returns the registered
// result or error. API clients and bots created with make_api()/make_bot() talk to it without a network.

#ifndef ASHPRENGER_TELEGRAM_MOCK_BOT_API_HPP
#define ASHPRENGER_TELEGRAM_MOCK_BOT_API_HPP

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "api.hpp"
#include "bot.hpp"
#include "http_server.hpp"

namespace ashprenger::telegram::testing {

    // In-process mock of the Telegram Bot API server for tests. It listens on http://127.0.0.1:<port>, answers
    // POST /bot<token>/<method> by the registered handler (or the default 404 error) and records every request.
    class mock_bot_api : public std::enable_shared_from_this<mock_bot_api> {
    public:
        // A recorded request: the method name, the parsed JSON parameters, the raw body and the HTTP request
        struct request_record {
            std::string method;
            json::value params {json::value::empty_object()};
            std::string body;
            http_request raw;
        };

        using result_handler = std::function<json::value(const request_record&)>;
        using raw_handler = std::function<http_response(const http_request&)>;

        static std::shared_ptr<mock_bot_api> create(asio::any_io_executor executor,
            std::string token = "TEST_TOKEN", http_server_options options = {}) {
            auto instance = std::shared_ptr<mock_bot_api>(
                new mock_bot_api(std::move(executor), std::move(token), std::move(options)));
            instance->install_route(instance);
            return instance;
        }

        // {"ok":true,"result":result}
        static http_response ok_response(const json::value& result) {
            json::object body;
            body.set("ok", true).set("result", result);
            http_response response;
            response.status = 200;
            response.content_type = "application/json; charset=utf-8";
            response.body = body.dump();
            return response;
        }

        // {"ok":false,"error_code":...,"description":...,"parameters":...}; the HTTP status follows api_code
        static http_response error_response(const int api_code, const std::string& description,
            const json::object& parameters = {}) {
            json::object body;
            body.set("ok", false).set("error_code", api_code).set("description", description);
            if (!parameters.empty()) body.set("parameters", parameters);
            http_response response;
            response.status = (api_code >= 400 && api_code < 600) ? api_code : 400;
            response.content_type = "application/json; charset=utf-8";
            response.body = body.dump();
            return response;
        }

        const std::string& token() const noexcept { return token_; }

        // Registers a successful method: handler returns the value of "result" for the request
        void on(std::string method, result_handler handler) {
            const std::string method_name = method;
            raw_handler wrapped = [handler = std::move(handler), method_name](const http_request& request) {
                request_record record;
                record.method = method_name;
                record.body = request.body;
                record.raw = request;
                try {
                    record.params = request.body.empty() ? json::value(json::object {}) : json::parse_value(request.body);
                } catch (...) {
                }
                return ok_response(handler(record));
            };
            std::lock_guard lock(mutex_);
            handlers_[std::move(method)] = std::move(wrapped);
        }

        // Registers a method that always answers with a Bot API error (api_code and description)
        void on_error(std::string method, const int api_code, std::string description,
            json::object parameters = {}) {
            raw_handler wrapped = [api_code, description = std::move(description), parameters = std::move(parameters)](
                                      const http_request&) { return error_response(api_code, description, parameters); };
            std::lock_guard lock(mutex_);
            handlers_[std::move(method)] = std::move(wrapped);
        }

        // A raw HTTP answer (non-JSON body, custom status, chunked-like cases written by the handler)
        void on_http(std::string method, raw_handler handler) {
            std::lock_guard lock(mutex_);
            handlers_[std::move(method)] = std::move(handler);
        }

        // Serves GET /file/bot<token>/<file_path> for api::download_file tests
        void on_file(std::string file_path, std::string content, std::string content_type = "application/octet-stream") {
            while (!file_path.empty() && file_path.front() == '/') file_path.erase(file_path.begin());
            http_response response;
            response.status = 200;
            response.content_type = std::move(content_type);
            response.body = std::move(content);
            const auto stored = std::make_shared<http_response>(std::move(response));
            server_->add_route("GET", "/file/bot" + token_ + "/" + std::move(file_path),
                [stored](const http_request&, http_server::respond_cb respond) { respond(*stored); });
        }

        // Binds 127.0.0.1:0 and starts serving; callback receives the chosen port
        void start(http_server::start_cb callback = {}) {
            auto self = shared_from_this();
            server_->async_start([self, callback = std::move(callback)](
                                     const error_code& ec, const std::uint16_t port) mutable {
                if (!ec) self->port_ = port;
                if (callback) callback(ec, port);
            });
        }

        void stop() { server_->stop(); }
        [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
        [[nodiscard]] std::string base_url() const { return "http://127.0.0.1:" + std::to_string(port_); }

        [[nodiscard]] api_options client_options() const {
            api_options options;
            options.base_url = base_url();
            options.request_timeout = std::chrono::seconds(5);
            return options;
        }

        [[nodiscard]] std::shared_ptr<api> make_api(asio::any_io_executor executor) const {
            return api::create(std::move(executor), token_, client_options());
        }

        [[nodiscard]] std::shared_ptr<bot> make_bot(asio::any_io_executor executor) const {
            return bot::create(executor, make_api(executor));
        }

        // All recorded requests in arrival order
        [[nodiscard]] std::vector<request_record> recorded() const {
            std::lock_guard lock(mutex_);
            return records_;
        }

        // Records of one method, in arrival order
        [[nodiscard]] std::vector<request_record> recorded(const std::string_view method) const {
            std::lock_guard lock(mutex_);
            std::vector<request_record> result;
            for (const auto& record : records_)
                if (record.method == method) result.push_back(record);
            return result;
        }

        // Number of recorded requests of one method
        [[nodiscard]] std::size_t request_count(const std::string_view method) const {
            std::lock_guard lock(mutex_);
            std::size_t count = 0;
            for (const auto& record : records_)
                if (record.method == method) ++count;
            return count;
        }

        // Forgets all recorded requests
        void clear_records() {
            std::lock_guard lock(mutex_);
            records_.clear();
        }

        [[nodiscard]] const std::shared_ptr<http_server>& server() const { return server_; }

    private:
        mock_bot_api(asio::any_io_executor executor, std::string token, http_server_options options)
            : token_(std::move(token)) {
            options.address = "127.0.0.1";
            options.port = 0;
            server_ = http_server::create(std::move(executor), options);
        }

        // Registers the POST /bot<token>/<method> route. The handler captures shared_ptr to the mock, so the route
        // cannot outlive the object even if the server is kept alive by the caller.
        void install_route(const std::shared_ptr<mock_bot_api>& self) {
            const std::string prefix = "/bot" + token_ + "/";
            std::weak_ptr<mock_bot_api> weak_self = self;
            server_->add_route_prefix("POST", prefix,
                [weak_self, prefix](const http_request& request, http_server::respond_cb respond) {
                    const auto self = weak_self.lock();
                    if (!self) {
                        respond(error_response(500, "Mock Bot API was destroyed"));
                        return;
                    }
                    const std::string method = method_of(request.path);
                    request_record record;
                    record.method = method;
                    record.body = request.body;
                    record.raw = request;
                    try {
                        record.params = request.body.empty()
                            ? json::value(json::object {}) : json::parse_value(request.body);
                    } catch (...) {
                    }
                    raw_handler handler;
                    {
                        std::lock_guard lock(self->mutex_);
                        self->records_.push_back(record);
                        if (const auto it = self->handlers_.find(method); it != self->handlers_.end())
                            handler = it->second;
                    }
                    if (!handler) {
                        respond(error_response(404, "Not Found: no mock handler for " + method));
                        return;
                    }
                    try {
                        respond(handler(request));
                    } catch (const std::exception& exception) {
                        respond(error_response(500, std::string("Mock handler error: ") + exception.what()));
                    } catch (...) {
                        respond(error_response(500, "Mock handler error"));
                    }
                });
        }

        // The method name is the last path segment: /bot<token>/sendMessage -> sendMessage
        [[nodiscard]] static std::string method_of(const std::string_view path) {
            const auto slash = path.rfind('/');
            if (slash == std::string_view::npos) return {};
            return std::string(path.substr(slash + 1));
        }

        std::string token_;
        std::shared_ptr<http_server> server_;
        mutable std::mutex mutex_;
        std::map<std::string, raw_handler> handlers_;
        std::vector<request_record> records_;
        std::uint16_t port_ {0};
    };

} // namespace ashprenger::telegram::testing

#endif //ASHPRENGER_TELEGRAM_MOCK_BOT_API_HPP
