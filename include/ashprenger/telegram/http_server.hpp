// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Small asynchronous HTTP/1.1 server on Boost.Asio: routes for webhooks and Mini App backends, static files.
//
// The server answers one request per connection (Connection: close) with Content-Length. Handlers may respond
// synchronously or later from another callback; respond() is thread-safe and must be called once. Static files are
// read synchronously by the default handler, so keep large downloads behind a reverse proxy.

#ifndef ASHPRENGER_TELEGRAM_HTTP_SERVER_HPP
#define ASHPRENGER_TELEGRAM_HTTP_SERVER_HPP

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/asio.hpp>

#include "error.hpp"
#include "mini_app.hpp"

namespace ashprenger::telegram {

    // A parsed HTTP request passed to route handlers and middleware
    struct http_request {
        std::string method;
        std::string target;     // the original request target with the query string
        std::string path;       // percent-decoded path without the query string
        std::string query;      // the raw query string
        std::string version;
        std::map<std::string, std::string> headers; // names in lowercase
        std::string body;

        // Case-insensitive header lookup (stored in lowercase)
        [[nodiscard]] std::optional<std::string> header(const std::string_view name) const {
            std::string key(name);
            for (char& c : key)
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            const auto it = headers.find(key);
            if (it == headers.end()) return std::nullopt;
            return it->second;
        }

        // Percent-decoded query parameter ("?a=1&b=hello%20world"); nullopt when absent
        [[nodiscard]] std::optional<std::string> query_param(const std::string_view name) const {
            std::size_t pos = 0;
            while (pos <= query.size()) {
                const auto amp = query.find('&', pos);
                const auto part = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
                const auto eq = part.find('=');
                const auto key = mini_app::form_decode(eq == std::string::npos ? part : part.substr(0, eq));
                if (key && *key == name) {
                    const auto value = mini_app::form_decode(eq == std::string::npos ? std::string_view {} : std::string_view(part).substr(eq + 1));
                    if (value) return value;
                }
                if (amp == std::string::npos) break;
                pos = amp + 1;
            }
            return std::nullopt;
        }

        // The Telegram Mini App initData of the request: X-Telegram-Init-Data or "Authorization: tma <initData>"
        [[nodiscard]] std::optional<std::string> mini_app_init_data() const {
            if (auto value = header("x-telegram-init-data")) return value;
            if (auto authorization = header("authorization")) {
                const std::string prefix = "tma ";
                if (authorization->size() > prefix.size() &&
                    authorization->compare(0, prefix.size(), prefix) == 0) {
                    return authorization->substr(prefix.size());
                }
            }
            return std::nullopt;
        }
    };

    // A response returned from a route handler. If file_path is set, the body is streamed from the file in
    // 64 KiB chunks instead of response.body.
    struct http_response {
        int status {200};
        std::string content_type {"application/json; charset=utf-8"};
        std::map<std::string, std::string> headers;
        std::string body;
        std::optional<std::filesystem::path> file_path;

        // JSON response (Content-Type: application/json)
        static http_response json(const int status, const json::value& value) {
            http_response response;
            response.status = status;
            response.content_type = "application/json; charset=utf-8";
            response.body = value.dump();
            return response;
        }

        // Plain text response (Content-Type: text/plain)
        static http_response text(const int status, std::string body) {
            http_response response;
            response.status = status;
            response.content_type = "text/plain; charset=utf-8";
            response.body = std::move(body);
            return response;
        }

        // HTML response (Content-Type: text/html)
        static http_response html(const int status, std::string body) {
            http_response response;
            response.status = status;
            response.content_type = "text/html; charset=utf-8";
            response.body = std::move(body);
            return response;
        }

        // The file is streamed in 64 KiB chunks by the server without loading it into memory
        static http_response file(const int status, std::filesystem::path path, std::string content_type = {}) {
            http_response response;
            response.status = status;
            response.file_path = std::move(path);
            if (!content_type.empty()) response.content_type = std::move(content_type);
            else response.content_type = "application/octet-stream";
            return response;
        }
    };

    // Server configuration: listen address/port (0 picks a free port), size limits, backlog and CORS headers for
    // Mini App backends
    struct http_server_options {
        std::string address {"127.0.0.1"};
        std::uint16_t port {8080};
        std::size_t max_header_size {64 * 1024};
        std::size_t max_body_size {4 * 1024 * 1024};
        int backlog {128};
        // Maximum time from accept until the complete request (headers + body) has been received; 0 disables it
        std::chrono::milliseconds read_timeout {30000};
        // Maximum time for one response write (per chunk for streamed files); 0 disables it
        std::chrono::milliseconds write_timeout {30000};
        // Maximum time a route handler may take between receiving the request and calling respond(); 0 disables it
        std::chrono::milliseconds response_timeout {60000};
        // Maximum number of simultaneously open connections; excess connections get 503; 0 means unlimited
        std::size_t max_connections {1024};
        // Adds Access-Control-Allow-* headers and answers OPTIONS with 204 for browser Mini Apps
        bool cors_enabled {false};
        std::string cors_allow_origin {"*"};
        std::string cors_allow_methods {"GET, POST, OPTIONS"};
        std::string cors_allow_headers {"Content-Type, X-Telegram-Init-Data, Authorization"};
    };

    // Asynchronous HTTP/1.1 server on a strand of the given executor. Handlers receive the request and a respond
    // callback that may be invoked synchronously or later from a callback/another thread (it must be called once).
    // Requests are processed one per connection; the server sends "Connection: close".
    class http_server : public std::enable_shared_from_this<http_server> {
    public:
        using respond_cb = std::function<void(http_response)>;
        using route_handler = std::function<void(const http_request&, respond_cb)>;
        using middleware = std::function<void(const http_request&, const respond_cb&, const std::function<void()>&)>;
        using start_cb = std::function<void(const error_code&, std::uint16_t port)>;

        static std::shared_ptr<http_server> create(asio::any_io_executor executor, http_server_options options = {}) {
            return std::shared_ptr<http_server>(new http_server(std::move(executor), std::move(options)));
        }

        virtual ~http_server() = default;

        // Exact route: "POST /webhook". The path must start with '/'.
        void add_route(std::string method, std::string path, route_handler handler) {
            std::lock_guard lock(routes_mutex_);
            for (char& c : method)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            for (auto& route : routes_) {
                if (route.method == method && route.path == path) {
                    route.handler = std::move(handler);
                    rebuild_snapshot_locked();
                    return;
                }
            }
            routes_.push_back(route_entry {std::move(method), std::move(path), std::move(handler)});
            rebuild_snapshot_locked();
        }

        // Prefix route: "POST /bot123:ABC/" matches "/bot123:ABC/sendMessage" and every other path under the prefix
        void add_route_prefix(std::string method, std::string prefix, route_handler handler) {
            std::lock_guard lock(routes_mutex_);
            for (char& c : method)
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            if (prefix.empty() || prefix.front() != '/') prefix.insert(prefix.begin(), '/');
            prefix_routes_.push_back(route_entry {std::move(method), std::move(prefix), std::move(handler)});
            rebuild_snapshot_locked();
        }

        // Middleware runs before route matching in registration order; call next() to continue or respond() to stop
        void use(middleware handler) {
            std::lock_guard lock(routes_mutex_);
            middlewares_.push_back(std::move(handler));
            rebuild_snapshot_locked();
        }

        // Registers a static directory under url_prefix ("/" or "/app"). GET serves the files, "/" maps to
        // index.html and any ".." segment or backslash in the decoded path is rejected with 403.
        void serve_static(std::string url_prefix, std::filesystem::path directory) {
            if (directory.empty()) throw std::invalid_argument("http_server::serve_static: empty directory");
            std::error_code path_ec;
            std::filesystem::path resolved = std::filesystem::absolute(directory, path_ec);
            if (path_ec) throw std::invalid_argument("http_server::serve_static: cannot resolve directory");
            std::lock_guard lock(routes_mutex_);
            while (url_prefix.size() > 1 && url_prefix.back() == '/') url_prefix.pop_back();
            if (url_prefix.empty() || url_prefix.front() != '/') url_prefix.insert(url_prefix.begin(), '/');
            static_roots_.push_back(static_entry {std::move(url_prefix), std::move(resolved)});
            rebuild_snapshot_locked();
        }

        // Invokes the start callback without letting its exception escape into the Asio handler
        static void invoke_start_callback(const start_cb& callback, const error_code& ec,
            const std::uint16_t port) noexcept {
            if (!callback) return;
            try {
                callback(ec, port);
            } catch (...) {
            }
        }

        // Binds and starts accepting connections. Port 0 asks the system for a free port (see port()).
        void async_start(start_cb callback = {}) {
            auto self = shared_from_this();
            asio::post(strand_, [this, self, callback = std::move(callback)]() mutable {
                if (running_.load()) {
                    invoke_start_callback(callback, make_error_code(asio::error::already_started), port_.load());
                    return;
                }
                error_code ec;
                const auto address = asio::ip::make_address(options_.address, ec);
                if (ec) {
                    invoke_start_callback(callback, ec, 0);
                    return;
                }
                acceptor_ = std::make_unique<asio::ip::tcp::acceptor>(strand_);
                const asio::ip::tcp::endpoint endpoint(address, options_.port);
                acceptor_->open(endpoint.protocol(), ec);
                if (!ec) acceptor_->set_option(asio::socket_base::reuse_address(true), ec);
                if (!ec) acceptor_->bind(endpoint, ec);
                if (!ec) acceptor_->listen(options_.backlog, ec);
                if (ec) {
                    acceptor_->close();
                    acceptor_.reset();
                    invoke_start_callback(callback, ec, 0);
                    return;
                }
                port_.store(acceptor_->local_endpoint().port());
                running_.store(true);
                stopping_ = false;
                invoke_start_callback(callback, {}, port_.load());
                accept();
            });
        }

        // Stops accepting and closes the active connections
        void stop() {
            auto self = shared_from_this();
            asio::post(strand_, [this, self] {
                stopping_ = true;
                running_.store(false);
                if (acceptor_) {
                    error_code ignored;
                    acceptor_->close(ignored);
                    acceptor_.reset();
                }
                const auto close_now = [](const std::shared_ptr<connection>& connection) {
                    connection->timer.cancel();
                    if (connection->socket.is_open()) {
                        error_code ignored;
                        connection->socket.close(ignored);
                    }
                };
                for (auto& connection : active_) close_now(connection);
                for (auto& connection : draining_) close_now(connection);
                active_.clear();
                draining_.clear();
            });
        }

        [[nodiscard]] std::uint16_t port() const { return port_.load(); }
        [[nodiscard]] bool running() const { return running_.load(); }

        // Reason phrase of the status line for the supported status codes
        [[nodiscard]] static std::string_view status_text(const int status) {
            switch (status) {
                case 200: return "OK";
                case 201: return "Created";
                case 204: return "No Content";
                case 301: return "Moved Permanently";
                case 302: return "Found";
                case 400: return "Bad Request";
                case 401: return "Unauthorized";
                case 403: return "Forbidden";
                case 404: return "Not Found";
                case 405: return "Method Not Allowed";
                case 408: return "Request Timeout";
                case 413: return "Payload Too Large";
                case 415: return "Unsupported Media Type";
                case 417: return "Expectation Failed";
                case 422: return "Unprocessable Entity";
                case 429: return "Too Many Requests";
                case 431: return "Request Header Fields Too Large";
                case 500: return "Internal Server Error";
                case 501: return "Not Implemented";
                case 502: return "Bad Gateway";
                case 503: return "Service Unavailable";
                case 504: return "Gateway Timeout";
                default: return "Unknown";
            }
        }

    private:
        struct route_entry {
            std::string method;
            std::string path;
            route_handler handler;
        };

        struct static_entry {
            std::string prefix;
            std::filesystem::path directory;
        };

        struct routing_snapshot {
            std::vector<route_entry> routes;
            std::vector<route_entry> prefix_routes;
            std::vector<middleware> middlewares;
            std::vector<static_entry> static_roots;
        };

        void rebuild_snapshot_locked() {
            auto snapshot = std::make_shared<routing_snapshot>();
            snapshot->routes = routes_;
            snapshot->prefix_routes = prefix_routes_;
            snapshot->middlewares = middlewares_;
            snapshot->static_roots = static_roots_;
            snapshot_ = std::move(snapshot);
        }

        // State of one accepted connection (receive buffer, response state and the optional streamed file)
        struct connection : std::enable_shared_from_this<connection> {
            asio::ip::tcp::socket socket;
            asio::steady_timer timer;
            std::string incoming;
            std::string body;
            std::string outgoing;
            std::array<char, 4096> chunk {};
            bool responded {false};
            std::shared_ptr<std::ifstream> file_stream;
            std::uintmax_t file_remaining {0};
            std::string file_chunk;

            explicit connection(const asio::any_io_executor& executor) : socket(executor), timer(executor) {}
        };

        http_server(asio::any_io_executor executor, http_server_options options)
            : executor_(std::move(executor)), strand_(asio::make_strand(executor_)), options_(std::move(options)),
              snapshot_(std::make_shared<routing_snapshot>()) {}

        // ASCII token characters allowed in HTTP header names (RFC 9110 tchar)
        static bool valid_header_name(const std::string_view text) {
            if (text.empty()) return false;
            for (const unsigned char c : text) {
                if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) continue;
                switch (c) {
                    case '!': case '#': case '$': case '%': case '&': case '\'': case '*': case '+':
                    case '-': case '.': case '^': case '_': case '`': case '|': case '~':
                        continue;
                    default: return false;
                }
            }
            return true;
        }

        // Response header values must not contain CR/LF or other control bytes (prevents header injection)
        static bool valid_header_value(const std::string_view text) {
            for (const unsigned char c : text) {
                if ((c < 0x20 && c != '\t') || c == 0x7f) return false;
            }
            return true;
        }

        // Decodes %XX escapes of the request path; false for a malformed escape
        static bool percent_decode(std::string_view input, std::string& output) {
            auto hex = [](const char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            output.clear();
            output.reserve(input.size());
            for (std::size_t i = 0; i < input.size(); ++i) {
                if (input[i] == '%') {
                    if (i + 2 >= input.size()) return false;
                    const int high = hex(input[i + 1]);
                    const int low = hex(input[i + 2]);
                    if (high < 0 || low < 0) return false;
                    output.push_back(static_cast<char>((high << 4) | low));
                    i += 2;
                } else {
                    output.push_back(input[i]);
                }
            }
            return true;
        }

        // Trims spaces and tabs around a header value
        static std::string_view trim_view(std::string_view text) {
            while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
            while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
            return text;
        }

        // Accepts the next connection and starts reading its header
        void accept() {
            if (stopping_ || !acceptor_) return;
            auto connection_ptr = std::make_shared<connection>(strand_);
            acceptor_->async_accept(connection_ptr->socket, [this, self = shared_from_this(), connection_ptr](
                const error_code& ec) {
                if (ec) {
                    if (!stopping_ && ec != asio::error::operation_aborted) accept();
                    return;
                }
                if (options_.max_connections != 0 && active_.size() >= options_.max_connections) {
                    if (draining_.size() >= options_.max_connections) {
                        // Already too many rejected connections waiting to drain: close immediately
                        if (connection_ptr->socket.is_open()) {
                            error_code ignored;
                            connection_ptr->socket.close(ignored);
                        }
                        accept();
                        return;
                    }
                    draining_.push_back(connection_ptr);
                    accept();
                    fail_request(connection_ptr, 503, "Server is busy");
                    return;
                }
                active_.push_back(connection_ptr);
                accept();
                if (options_.read_timeout.count() > 0) {
                    connection_ptr->timer.expires_after(options_.read_timeout);
                    auto self = shared_from_this();
                    connection_ptr->timer.async_wait([self, connection_ptr](const error_code& timer_ec) {
                        if (!timer_ec) self->close_connection(connection_ptr);
                    });
                }
                read_header(connection_ptr);
            });
        }

        void close_connection(const std::shared_ptr<connection>& connection) {
            connection->timer.cancel();
            if (connection->socket.is_open()) {
                error_code ignored;
                connection->socket.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
                connection->socket.close(ignored);
            }
            std::erase(active_, connection);
            std::erase(draining_, connection);
        }

        // Answers with a Bot-API-style JSON error {"ok":false,"error_code":status,"description":...}
        void fail_request(const std::shared_ptr<connection>& connection, const int status, const std::string& message) {
            http_response response = http_response::json(status, json::object{
                {"ok", false}, {"error_code", status}, {"description", message}});
            respond(connection, std::move(response));
        }

        // Thread-safe respond(): continues on the server strand when called from another thread
        void respond(const std::shared_ptr<connection>& connection, http_response response) {
            // Serialize responses that a handler calls from another thread
            auto self = shared_from_this();
            if (strand_.running_in_this_thread()) {
                send_response(connection, std::move(response));
            } else {
                asio::post(strand_, [self, connection, response = std::move(response)]() mutable {
                    self->send_response(connection, std::move(response));
                });
            }
        }

        // Adds Access-Control-Allow-* headers when CORS is enabled (existing headers are kept)
        static void add_cors_headers(const http_server_options& options, http_response& response) {
            if (!options.cors_enabled) return;
            if (!response.headers.contains("Access-Control-Allow-Origin"))
                response.headers["Access-Control-Allow-Origin"] = options.cors_allow_origin;
            if (!response.headers.contains("Access-Control-Allow-Methods"))
                response.headers["Access-Control-Allow-Methods"] = options.cors_allow_methods;
            if (!response.headers.contains("Access-Control-Allow-Headers"))
                response.headers["Access-Control-Allow-Headers"] = options.cors_allow_headers;
        }

        // Arms/resets the timer that closes a connection whose response write stalls
        void arm_write_timeout(const std::shared_ptr<connection>& connection) {
            if (options_.write_timeout.count() <= 0) return;
            connection->timer.expires_after(options_.write_timeout);
            auto self = shared_from_this();
            connection->timer.async_wait([self, connection](const error_code& ec) {
                if (ec) return;
                if (connection->socket.is_open()) {
                    error_code ignored;
                    connection->socket.close(ignored);
                }
                self->close_connection(connection);
            });
        }

        // Arms the handler response timeout: a route that never calls respond() gets 504 and the connection closes
        void arm_response_timeout(const std::shared_ptr<connection>& connection) {
            if (options_.response_timeout.count() <= 0) return;
            connection->timer.expires_after(options_.response_timeout);
            auto self = shared_from_this();
            connection->timer.async_wait([self, connection](const error_code& ec) {
                if (ec || connection->responded) return;
                self->fail_request(connection, 504, "The request handler timed out");
            });
        }

        // Writes the status line, headers and body (or the file header followed by write_file_chunk)
        void send_response(const std::shared_ptr<connection>& connection, http_response response) {
            if (connection->responded || stopping_ || !connection->socket.is_open()) return;
            connection->timer.cancel();

            std::uintmax_t file_size = 0;
            std::shared_ptr<std::ifstream> file_stream;
            if (response.file_path) {
                error_code path_ec;
                std::filesystem::path resolved_path = std::filesystem::weakly_canonical(*response.file_path, path_ec);
                if (path_ec) resolved_path = *response.file_path;
                const bool regular = !path_ec && std::filesystem::is_regular_file(resolved_path, path_ec);
                auto stream = regular && !path_ec
                    ? std::make_shared<std::ifstream>(resolved_path, std::ios::binary)
                    : std::make_shared<std::ifstream>();
                bool ok = regular && !path_ec && static_cast<bool>(*stream);
                if (ok) {
                    stream->seekg(0, std::ios::end);
                    const auto end_pos = stream->tellg();
                    if (end_pos < 0) ok = false;
                    else {
                        file_size = static_cast<std::uintmax_t>(end_pos);
                        stream->seekg(0, std::ios::beg);
                        if (!*stream) ok = false;
                    }
                }
                if (!ok) {
                    response = http_response::json(404, json::object{
                        {"ok", false}, {"error_code", 404}, {"description", "Not Found"}});
                    response.file_path.reset();
                } else {
                    file_stream = std::move(stream);
                    response.body.clear();
                }
            }
            connection->responded = true;
            add_cors_headers(options_, response);

            std::string head = "HTTP/1.1 " + std::to_string(response.status) + " " +
                std::string(status_text(response.status)) + "\r\n";
            const std::string& content_type =
                valid_header_value(response.content_type) ? response.content_type : std::string("application/octet-stream");
            head.append("Content-Type: ").append(content_type).append("\r\n");
            head.append("Content-Length: ")
                .append(std::to_string(file_stream ? file_size : response.body.size())).append("\r\n");
            head.append("Connection: close\r\n");
            for (const auto& [name, value] : response.headers) {
                if (!valid_header_name(name) || !valid_header_value(value)) continue;
                std::string lower = name;
                for (char& c : lower)
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                if (lower == "content-length" || lower == "connection" || lower == "content-type") continue;
                head.append(name).append(": ").append(value).append("\r\n");
            }
            head.append("\r\n");

            auto self = shared_from_this();
            if (file_stream) {
                connection->file_stream = file_stream;
                connection->file_remaining = file_size;
                connection->outgoing = std::move(head);
                arm_write_timeout(connection);
                asio::async_write(connection->socket, asio::buffer(connection->outgoing),
                    [self, connection](const error_code& ec, std::size_t) {
                        if (ec) {
                            self->close_connection(connection);
                            return;
                        }
                        self->write_file_chunk(connection);
                    });
                return;
            }
            connection->outgoing = std::move(head);
            connection->outgoing.append(response.body);
            arm_write_timeout(connection);
            asio::async_write(connection->socket, asio::buffer(connection->outgoing),
                [self, connection](const error_code&, std::size_t) {
                    self->close_connection(connection);
                });
        }

        // Streams the next 64 KiB chunk of response.file_path
        void write_file_chunk(const std::shared_ptr<connection>& connection) {
            if (stopping_ || !connection->file_stream || !connection->socket.is_open()) {
                close_connection(connection);
                return;
            }
            if (connection->file_remaining == 0) {
                close_connection(connection);
                return;
            }
            const std::size_t want = static_cast<std::size_t>(
                std::min<std::uintmax_t>(connection->file_remaining, 64 * 1024));
            connection->file_chunk.resize(want);
            connection->file_stream->read(connection->file_chunk.data(), static_cast<std::streamsize>(want));
            const auto got = static_cast<std::size_t>(connection->file_stream->gcount());
            if (got == 0) {
                close_connection(connection);
                return;
            }
            connection->file_chunk.resize(got);
            connection->file_remaining -= got;
            auto self = shared_from_this();
            arm_write_timeout(connection);
            asio::async_write(connection->socket, asio::buffer(connection->file_chunk),
                [self, connection](const error_code& ec, std::size_t) {
                    if (ec || connection->file_remaining == 0) {
                        self->close_connection(connection);
                        return;
                    }
                    self->write_file_chunk(connection);
                });
        }

        // Reads the request line and headers, validates the limits and then reads the body
        void read_header(const std::shared_ptr<connection>& connection) {
            auto self = shared_from_this();
            connection->socket.async_read_some(asio::buffer(connection->chunk),
                [this, self, connection](const error_code& ec, const std::size_t size) {
                    if (ec || size == 0) {
                        close_connection(connection);
                        return;
                    }
                    connection->incoming.append(connection->chunk.data(), size);
                    const auto header_end = connection->incoming.find("\r\n\r\n");
                    if (header_end == std::string::npos) {
                        if (connection->incoming.size() > options_.max_header_size) {
                            fail_request(connection, 431, "Request header fields too large");
                            return;
                        }
                        read_header(connection);
                        return;
                    }
                    if (header_end + 4 > options_.max_header_size) {
                        fail_request(connection, 431, "Request header fields too large");
                        return;
                    }
                    auto request = std::make_unique<http_request>();
                    const std::string_view head(connection->incoming.data(), header_end);
                    const auto line_end = head.find("\r\n");
                    const std::string_view request_line = line_end == std::string_view::npos ? head : head.substr(0, line_end);
                    const auto first_space = request_line.find(' ');
                    const auto second_space = first_space == std::string_view::npos
                        ? std::string_view::npos : request_line.find(' ', first_space + 1);
                    if (first_space == std::string_view::npos || second_space == std::string_view::npos ||
                        request_line.substr(second_space + 1).find("HTTP/") != 0) {
                        fail_request(connection, 400, "Malformed request line");
                        return;
                    }
                    request->method = std::string(request_line.substr(0, first_space));
                    request->target = std::string(request_line.substr(first_space + 1, second_space - first_space - 1));
                    request->version = std::string(request_line.substr(second_space + 1));
                    const auto question = request->target.find('?');
                    const std::string_view raw_path = question == std::string::npos
                        ? std::string_view(request->target) : std::string_view(request->target).substr(0, question);
                    if (question != std::string::npos) request->query = request->target.substr(question + 1);
                    if (!percent_decode(raw_path, request->path) ||
                        request->path.find('\0') != std::string::npos) {
                        fail_request(connection, 400, "Malformed path");
                        return;
                    }

                    // Headers
                    std::size_t position = line_end == std::string_view::npos ? head.size() : line_end + 2;
                    while (position < head.size()) {
                        const auto end = head.find("\r\n", position);
                        const auto line = end == std::string_view::npos
                            ? head.substr(position) : head.substr(position, end - position);
                        position = end == std::string_view::npos ? head.size() : end + 2;
                        if (line.empty()) continue;
                        const auto colon = line.find(':');
                        if (colon == std::string_view::npos) continue;
                        std::string name(trim_view(line.substr(0, colon)));
                        for (char& c : name)
                            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        // Duplicate Content-Length is ambiguous (request smuggling behind a proxy): reject it
                        if (name == "content-length" && request->headers.contains(name)) {
                            fail_request(connection, 400, "Duplicate Content-Length");
                            return;
                        }
                        if (name == "expect" && request->headers.contains(name)) {
                            fail_request(connection, 400, "Duplicate Expect");
                            return;
                        }
                        request->headers[name] = std::string(trim_view(line.substr(colon + 1)));
                    }

                    if (request->headers.contains("transfer-encoding")) {
                        fail_request(connection, 501, "Transfer-Encoding is not supported; send Content-Length");
                        return;
                    }
                    bool expect_continue = false;
                    if (const auto it = request->headers.find("expect"); it != request->headers.end()) {
                        std::string value = it->second;
                        for (char& c : value)
                            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                        if (value != "100-continue") {
                            fail_request(connection, 417, "Expect header is not supported");
                            return;
                        }
                        expect_continue = true;
                    }
                    std::size_t content_length = 0;
                    if (const auto it = request->headers.find("content-length"); it != request->headers.end()) {
                        const auto value = trim_view(it->second);
                        const auto [ptr, parse_ec] = std::from_chars(value.data(), value.data() + value.size(),
                            content_length);
                        if (parse_ec != std::errc {} || ptr != value.data() + value.size()) {
                            fail_request(connection, 400, "Invalid Content-Length");
                            return;
                        }
                    }
                    if (content_length > options_.max_body_size) {
                        fail_request(connection, 413, "The body is too large");
                        return;
                    }
                    const std::size_t body_start = header_end + 4;
                    std::string remaining = connection->incoming.substr(body_start);
                    connection->incoming.clear();
                    auto proceed = [this, self, connection, request = std::move(request), content_length,
                                        remaining = std::move(remaining)]() mutable {
                        read_request_body(connection, std::move(request), content_length, std::move(remaining));
                    };
                    if (expect_continue && content_length > 0) {
                        auto interim = std::make_shared<const std::string>("HTTP/1.1 100 Continue\r\n\r\n");
                        asio::async_write(connection->socket, asio::buffer(*interim),
                            [this, self, connection, interim, proceed = std::move(proceed)](
                                const error_code& write_ec, std::size_t) mutable {
                                if (write_ec) {
                                    close_connection(connection);
                                    return;
                                }
                                proceed();
                            });
                        return;
                    }
                    proceed();
                });
        }

        // Reads the request body (or dispatches immediately when it already arrived with the headers)
        void read_request_body(const std::shared_ptr<connection>& connection,
            std::unique_ptr<http_request> request, const std::size_t content_length, std::string remaining) {
            if (remaining.size() >= content_length) {
                request->body = remaining.substr(0, content_length);
                dispatch(connection, std::move(request));
                return;
            }
            connection->body = std::move(remaining);
            auto self = shared_from_this();
            auto read_buffer = std::make_shared<std::string>(content_length - connection->body.size(), '\0');
            asio::async_read(connection->socket, asio::buffer(read_buffer->data(), read_buffer->size()),
                [this, self, connection, request = std::move(request), read_buffer](
                    const error_code& body_ec, std::size_t) mutable {
                    if (body_ec) {
                        close_connection(connection);
                        return;
                    }
                    connection->body.append(*read_buffer);
                    request->body = std::move(connection->body);
                    dispatch(connection, std::move(request));
                });
        }

        // Runs the middleware chain and then the route matching; OPTIONS is answered with 204 when CORS is on
        void dispatch(const std::shared_ptr<connection>& connection, std::unique_ptr<http_request> request) {
            const auto shared_request = std::shared_ptr<http_request>(std::move(request));
            connection->timer.cancel(); // the full request is received: read timeout no longer applies
            arm_response_timeout(connection);
            auto self = shared_from_this();
            auto respond_cb = [self, connection](http_response response) {
                self->respond(connection, std::move(response));
            };
            if (options_.cors_enabled && shared_request->method == "OPTIONS") {
                http_response response;
                response.status = 204;
                response.content_type = "text/plain";
                response.body.clear();
                respond_cb(std::move(response));
                return;
            }
            std::shared_ptr<const routing_snapshot> snapshot;
            {
                std::lock_guard lock(routes_mutex_);
                snapshot = snapshot_;
            }
            auto index = std::make_shared<std::size_t>(0);
            auto next = std::make_shared<std::function<void()>>();
            *next = [this, self, connection, shared_request, respond_cb, snapshot, index, next]() {
                if (*index < snapshot->middlewares.size()) {
                    const auto& item = snapshot->middlewares[(*index)++];
                    auto called = std::make_shared<bool>(false);
                    std::function<void()> once = [called, next] {
                        if (*called) return;
                        *called = true;
                        (*next)();
                    };
                    try {
                        item(*shared_request, respond_cb, once);
                    } catch (const std::exception& exception) {
                        fail_request(connection, 500, std::string("Middleware error: ") + exception.what());
                    } catch (...) {
                        fail_request(connection, 500, "Middleware error");
                    }
                    return;
                }
                self->dispatch_route(connection, shared_request, respond_cb);
            };
            (*next)();
        }

        // Exact routes first, then prefix routes, then static files; 405 for a known path with another method
        void dispatch_route(const std::shared_ptr<connection>& connection,
            const std::shared_ptr<http_request>& shared_request, const respond_cb& respond_cb) {
            std::shared_ptr<const routing_snapshot> snapshot;
            {
                std::lock_guard lock(routes_mutex_);
                snapshot = snapshot_;
            }
            bool path_matched = false;
            auto try_routes = [&](const std::vector<route_entry>& routes, const bool prefix) -> bool {
                for (const auto& route : routes) {
                    const bool path_matches = prefix
                        ? shared_request->path.starts_with(route.path)
                        : route.path == shared_request->path;
                    if (!path_matches) continue;
                    path_matched = true;
                    if (route.method != shared_request->method) continue;
                    try {
                        route.handler(*shared_request, respond_cb);
                    } catch (const std::exception& exception) {
                        fail_request(connection, 500, std::string("Handler error: ") + exception.what());
                    } catch (...) {
                        fail_request(connection, 500, "Handler error");
                    }
                    return true;
                }
                return false;
            };
            if (try_routes(snapshot->routes, false)) return;
            if (try_routes(snapshot->prefix_routes, true)) return;
            if (path_matched) {
                fail_request(connection, 405, "Method Not Allowed");
                return;
            }
            if (shared_request->method == "GET" &&
                serve_static_request(*shared_request, snapshot->static_roots, connection)) return;
            fail_request(connection, 404, "Not Found");
        }

        // Content type of a static file by its extension (html, css, js, json, images, wasm)
        static std::string mime_type(const std::filesystem::path& path) {
            std::string extension = path.extension().string();
            for (char& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (extension == ".html" || extension == ".htm") return "text/html; charset=utf-8";
            if (extension == ".css") return "text/css; charset=utf-8";
            if (extension == ".js" || extension == ".mjs") return "text/javascript; charset=utf-8";
            if (extension == ".json" || extension == ".map") return "application/json; charset=utf-8";
            if (extension == ".svg") return "image/svg+xml";
            if (extension == ".png") return "image/png";
            if (extension == ".jpg" || extension == ".jpeg") return "image/jpeg";
            if (extension == ".webp") return "image/webp";
            if (extension == ".ico") return "image/x-icon";
            if (extension == ".wasm") return "application/wasm";
            if (extension == ".txt") return "text/plain; charset=utf-8";
            return "application/octet-stream";
        }

        // Resolves a GET request against the registered static roots; returns false when no root matches
        bool serve_static_request(const http_request& request, const std::vector<static_entry>& static_roots,
            const std::shared_ptr<connection>& connection) {
            for (const auto& entry : static_roots) {
                const auto& prefix = entry.prefix;
                bool matches = false;
                std::string relative;
                if (prefix == "/") {
                    matches = true;
                    relative = request.path;
                } else if (request.path == prefix) {
                    matches = true;
                    relative = "/";
                } else if (request.path.size() > prefix.size() && request.path.starts_with(prefix) &&
                           request.path[prefix.size()] == '/') {
                    matches = true;
                    relative = request.path.substr(prefix.size());
                }
                if (!matches) continue;

                if (relative.empty() || relative.back() == '/') {
                    relative.append("index.html");
                }
                const auto first_non_slash = relative.find_first_not_of('/');
                relative.erase(0, first_non_slash == std::string::npos ? relative.size() : first_non_slash);
                if (relative.empty()) {
                    fail_request(connection, 404, "Not Found");
                    return true;
                }
                // Reject traversal: after decoding, no ".." segment and no backslash or NUL is allowed
                const std::filesystem::path relative_path{relative};
                bool unsafe = false;
                for (const auto& part : relative_path) {
                    if (part == "..") {
                        unsafe = true;
                        break;
                    }
                }
                if (unsafe || relative.find('\\') != std::string::npos ||
                    relative.find('\0') != std::string::npos) {
                    fail_request(connection, 403, "Forbidden");
                    return true;
                }
                error_code file_ec;
                const auto root = std::filesystem::weakly_canonical(entry.directory, file_ec);
                if (file_ec) {
                    fail_request(connection, 404, "Not Found");
                    return true;
                }
                const std::filesystem::path candidate = entry.directory / relative_path;
                if (!std::filesystem::is_regular_file(candidate, file_ec)) {
                    fail_request(connection, 404, "Not Found");
                    return true;
                }
                // Symlinks inside the static root must not escape it: compare canonical files with the canonical root
                const auto resolved = std::filesystem::canonical(candidate, file_ec);
                if (file_ec) {
                    fail_request(connection, 404, "Not Found");
                    return true;
                }
                const auto inside = resolved.lexically_relative(root);
                bool outside = inside.empty();
                for (const auto& part : inside) {
                    if (part == "..") {
                        outside = true;
                        break;
                    }
                }
                if (outside) {
                    fail_request(connection, 403, "Forbidden");
                    return true;
                }
                http_response response = http_response::file(200, resolved, mime_type(resolved));
                response.headers["Cache-Control"] = "no-cache";
                respond(connection, std::move(response));
                return true;
            }
            return false;
        }

        asio::any_io_executor executor_;
        asio::strand<asio::any_io_executor> strand_;
        http_server_options options_;
        std::unique_ptr<asio::ip::tcp::acceptor> acceptor_;
        mutable std::mutex routes_mutex_;
        std::vector<route_entry> routes_;
        std::vector<route_entry> prefix_routes_;
        std::vector<middleware> middlewares_;
        std::vector<static_entry> static_roots_;
        std::shared_ptr<const routing_snapshot> snapshot_;
        std::vector<std::shared_ptr<connection>> active_;
        std::vector<std::shared_ptr<connection>> draining_;
        std::atomic<std::uint16_t> port_ {0};
        std::atomic<bool> running_ {false};
        bool stopping_ {false};
    };

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_HTTP_SERVER_HPP
