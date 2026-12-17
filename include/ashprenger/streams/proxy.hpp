// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// SOCKS5 and HTTP CONNECT proxies in front of tcp_stream.
//
// S8: a SOCKS5 / HTTP CONNECT proxy in front of tcp_stream. The socket is connected to the proxy, the tunnel is
// opened to the target and the socket is handed to tcp_stream::async_adopt, so TLS, timeouts and the strand of the
// stream work exactly as for a direct connection.

#ifndef ASHPRENGER_STREAM_PROXY_HPP
#define ASHPRENGER_STREAM_PROXY_HPP

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/asio.hpp>

#include "tcp_stream.hpp"

namespace ashprenger::streams {
    // The proxy protocol: none connects directly, socks5 and http_connect tunnel through the proxy.
    enum class proxy_kind { none, socks5, http_connect };

    // Settings of one proxy connection. username/password are optional; timeout covers resolving, connecting
    // to the proxy and its handshake (SOCKS5 or HTTP CONNECT).
    struct proxy_options {
        proxy_kind kind {proxy_kind::none};   // none: direct connection through async_connect
        std::string host;                     // proxy host name or address
        uint16_t port {0};                    // proxy port
        std::string username;                 // optional SOCKS5/HTTP proxy user
        std::string password;                 // optional password (both must be empty or both set)
        std::chrono::milliseconds timeout {30000};   // limit of the whole proxy handshake
    };

    namespace proxy_detail {
        inline std::string base64(const std::string_view text) {
            static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string result;
            std::size_t i = 0;
            while (i + 2 < text.size()) {
                const unsigned value = static_cast<unsigned>(static_cast<unsigned char>(text[i])) << 16
                    | static_cast<unsigned>(static_cast<unsigned char>(text[i + 1])) << 8
                    | static_cast<unsigned>(static_cast<unsigned char>(text[i + 2]));
                result.push_back(table[value >> 18 & 63]);
                result.push_back(table[value >> 12 & 63]);
                result.push_back(table[value >> 6 & 63]);
                result.push_back(table[value & 63]);
                i += 3;
            }
            if (i < text.size()) {
                unsigned value = static_cast<unsigned>(static_cast<unsigned char>(text[i])) << 16;
                if (i + 1 < text.size()) value |= static_cast<unsigned>(static_cast<unsigned char>(text[i + 1])) << 8;
                result.push_back(table[value >> 18 & 63]);
                result.push_back(table[value >> 12 & 63]);
                result.push_back(i + 1 < text.size() ? table[value >> 6 & 63] : '=');
                result.push_back('=');
            }
            return result;
        }

        inline boost::system::error_code proxy_error(const boost::system::errc::errc_t code) {
            return boost::system::errc::make_error_code(code);
        }

        inline bool valid_http_component(const std::string_view text) noexcept {
            return !text.empty() && std::all_of(text.begin(), text.end(), [](const unsigned char c) {
                return c > 0x20 && c != 0x7F;
            });
        }

        class proxy_connector : public std::enable_shared_from_this<proxy_connector> {
        public:
            proxy_connector(std::shared_ptr<tcp_stream> stream, std::string host, const uint16_t port,
                proxy_options proxy, tcp_stream::connect_cb_t callback)
                : stream_(std::move(stream)),
                  target_host_(std::move(host)),
                  target_port_(port),
                  proxy_(std::move(proxy)),
                  callback_(std::move(callback)),
                  resolver_(stream_->get_executor()),
                  socket_(stream_->get_executor()),
                  timer_(stream_->get_executor()) {}

            void start() {
                if (proxy_.host.empty() || proxy_.port == 0
                    || (proxy_.kind == proxy_kind::http_connect && !valid_http_component(target_host_))) {
                    asio::post(stream_->get_executor(), [self = shared_from_this()] {
                        self->fail(asio::error::invalid_argument);
                    });
                    return;
                }
                timer_.expires_after(proxy_.timeout);
                timer_.async_wait([self = shared_from_this()](const error_code& ec) {
                    if (!ec) self->fail(asio::error::timed_out);
                });
                resolver_.async_resolve(proxy_.host, std::to_string(proxy_.port),
                    [self = shared_from_this()](const error_code& ec, const tcp::resolver::results_type& results) {
                        if (ec) return self->fail(ec);
                        asio::async_connect(self->socket_, results,
                            [self](const error_code& connect_ec, const tcp::endpoint& endpoint) {
                                if (connect_ec) return self->fail(connect_ec);
                                self->endpoint_ = endpoint;
                                if (self->proxy_.kind == proxy_kind::socks5) self->start_socks5();
                                else self->start_http();
                            });
                    });
            }

        private:
            std::shared_ptr<tcp_stream> stream_;
            std::string target_host_;
            uint16_t target_port_;
            proxy_options proxy_;
            tcp_stream::connect_cb_t callback_;
            tcp::resolver resolver_;
            tcp::socket socket_;
            asio::steady_timer timer_;
            tcp::endpoint endpoint_;
            std::string header_;
            bool finished_ {false};

            void send_text(const std::string& text, std::function<void()> next) {
                const auto data = std::make_shared<const std::string>(text);
                asio::async_write(socket_, asio::buffer(*data),
                    [self = shared_from_this(), this, data, next = std::move(next)](const error_code& ec, std::size_t) {
                        if (ec) return fail(ec);
                        next();
                    });
            }

            void read_exact(const std::size_t size, std::function<void(std::string)> next) {
                const auto buffer = std::make_shared<std::string>(size, '\0');
                asio::async_read(socket_, asio::buffer(buffer->data(), size),
                    [self = shared_from_this(), this, buffer, next = std::move(next)](const error_code& ec, std::size_t) {
                        if (ec) return fail(ec);
                        next(std::move(*buffer));
                    });
            }

            void adopt() {
                timer_.cancel();
                finished_ = true;
                auto callback = std::move(callback_);
                stream_->async_adopt(std::move(socket_), endpoint_, std::move(callback));
            }

            void fail(const error_code& ec) {
                if (finished_) return;
                finished_ = true;
                timer_.cancel();
                resolver_.cancel();
                if (socket_.is_open()) {
                    error_code ignored;
                    socket_.close(ignored);     // NOLINT(*-unused-return-value)
                }
                if (callback_) callback_(ec, {});
            }

            // ---------------------------------------------------------------- SOCKS5 (RFC 1928/1929)
            void start_socks5() {
                const bool has_username = !proxy_.username.empty();
                const bool has_password = !proxy_.password.empty();
                if (has_username != has_password
                    || (has_username && (proxy_.username.size() > 255 || proxy_.password.size() > 255)))
                    return fail(proxy_error(boost::system::errc::invalid_argument));
                const bool auth = has_username;
                const std::string greeting = std::string("\x05\x01") + static_cast<char>(auth ? 0x02 : 0x00);
                send_text(greeting, [self = shared_from_this()] { self->socks5_method(); });
            }

            void socks5_method() {
                read_exact(2, [self = shared_from_this()](std::string reply) {
                    if (reply[0] != '\x05') return self->fail(proxy_error(boost::system::errc::protocol_error));
                    const auto method = static_cast<unsigned char>(reply[1]);
                    const bool offered_auth = !self->proxy_.username.empty();
                    if (method == 0x00) {
                        // We offered only the method that matches our configuration
                        if (offered_auth) return self->fail(proxy_error(boost::system::errc::protocol_error));
                        return self->socks5_connect();
                    }
                    if (method != 0x02) return self->fail(proxy_error(boost::system::errc::permission_denied));
                    if (!offered_auth) return self->fail(proxy_error(boost::system::errc::protocol_error));
                    if (self->proxy_.password.empty()
                        || self->proxy_.username.size() > 255 || self->proxy_.password.size() > 255)
                        return self->fail(proxy_error(boost::system::errc::invalid_argument));
                    std::string auth;
                    auth.push_back('\x01');
                    auth.push_back(static_cast<char>(self->proxy_.username.size()));
                    auth += self->proxy_.username;
                    auth.push_back(static_cast<char>(self->proxy_.password.size()));
                    auth += self->proxy_.password;
                    self->send_text(auth, [self] { self->socks5_auth(); });
                });
            }

            void socks5_auth() {
                read_exact(2, [self = shared_from_this()](std::string reply) {
                    if (reply[0] != '\x01' || reply[1] != '\x00')
                        return self->fail(proxy_error(boost::system::errc::permission_denied));
                    self->socks5_connect();
                });
            }

            void socks5_connect() {
                boost::system::error_code address_ec;
                const auto address = asio::ip::make_address(target_host_, address_ec);
                std::string request("\x05\x01\x00", 3);
                if (!address_ec) {
                    if (address.is_v4()) {
                        request.push_back('\x01');
                        const auto bytes = address.to_v4().to_bytes();
                        request.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                    } else {
                        request.push_back('\x04');
                        const auto bytes = address.to_v6().to_bytes();
                        request.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                    }
                } else {
                    if (target_host_.size() > 255) return fail(proxy_error(boost::system::errc::invalid_argument));
                    request.push_back('\x03');
                    request.push_back(static_cast<char>(static_cast<unsigned char>(target_host_.size())));
                    request += target_host_;
                }
                request.push_back(static_cast<char>(target_port_ >> 8));
                request.push_back(static_cast<char>(target_port_ & 0xFF));
                send_text(request, [self = shared_from_this()] { self->socks5_reply(); });
            }

            void socks5_reply() {
                read_exact(4, [self = shared_from_this()](std::string reply) {
                    if (reply[0] != '\x05') return self->fail(proxy_error(boost::system::errc::protocol_error));
                    if (reply[2] != '\x00') return self->fail(proxy_error(boost::system::errc::protocol_error));
                    if (reply[1] != '\x00') return self->fail(proxy_error(boost::system::errc::connection_refused));
                    const auto type = static_cast<unsigned char>(reply[3]);
                    if (type == 0x01) {
                        self->read_exact(6, [self](std::string) { self->adopt(); });
                    } else if (type == 0x04) {
                        self->read_exact(18, [self](std::string) { self->adopt(); });
                    } else if (type == 0x03) {
                        self->read_exact(1, [self](std::string length) {
                            const auto size = static_cast<std::size_t>(static_cast<unsigned char>(length[0])) + 2;
                            self->read_exact(size, [self](std::string) { self->adopt(); });
                        });
                    } else {
                        self->fail(proxy_error(boost::system::errc::protocol_error));
                    }
                });
            }

            // ---------------------------------------------------------------- HTTP CONNECT (RFC 9110 9.3.6)
            void start_http() {
                std::string host = target_host_;
                if (!host.starts_with('[')) {
                    boost::system::error_code address_ec;
                    const auto address = asio::ip::make_address(target_host_, address_ec);
                    if (!address_ec && address.is_v6()) host = "[" + host + "]";
                }
                const std::string authority = host + ":" + std::to_string(target_port_);
                std::string request = "CONNECT " + authority + " HTTP/1.1\r\nHost: " + authority + "\r\n";
                if (!proxy_.username.empty())
                    request += "Proxy-Authorization: Basic " + base64(proxy_.username + ":" + proxy_.password) + "\r\n";
                request += "\r\n";
                send_text(request, [self = shared_from_this()] { self->read_http_header(); });
            }

            // The header is peeked in chunks and then exactly the header bytes are consumed, so nothing of the tunnel
            // (the beginning of TLS, for example) is read into a buffer that is thrown away when the socket goes to
            // tcp_stream::async_adopt
            void read_http_header() {
                if (header_.size() >= 64 * 1024) return fail(asio::error::message_size);
                const auto peek = std::make_shared<std::array<char, 4096>>();
                socket_.async_receive(asio::buffer(*peek), asio::socket_base::message_peek,
                    [self = shared_from_this(), this, peek](const error_code& ec, const std::size_t bytes) {
                        if (ec) return fail(ec);
                        if (bytes == 0) return fail(asio::error::eof);
                        std::string combined(header_);
                        combined.append(peek->data(), bytes);
                        const auto end = combined.find("\r\n\r\n");
                        std::size_t consume = 0;
                        bool complete = false;
                        if (end != std::string::npos) {
                            const auto header_size = end + 4;
                            if (header_size > 64 * 1024) return fail(asio::error::message_size);
                            consume = header_size - header_.size();
                            complete = true;
                        } else {
                            if (combined.size() > 64 * 1024) return fail(asio::error::message_size);
                            consume = bytes;
                        }
                        const auto chunk = std::make_shared<std::string>(consume, '\0');
                        asio::async_read(socket_, asio::buffer(chunk->data(), consume),
                            [self, this, chunk, complete](const error_code& read_ec, std::size_t) {
                                if (read_ec) return fail(read_ec);
                                header_.append(*chunk);
                                if (complete) process_http_header();
                                else read_http_header();
                            });
                    });
            }

            void process_http_header() {
                const auto line_end = header_.find("\r\n");
                const std::string line = header_.substr(0, line_end == std::string::npos ? header_.size() : line_end);
                if (!line.starts_with("HTTP/")) return fail(proxy_error(boost::system::errc::protocol_error));
                const auto space = line.find(' ');
                int code = 0;
                if (space == std::string::npos) return fail(proxy_error(boost::system::errc::protocol_error));
                const auto [ptr, parse_ec] = std::from_chars(line.data() + space + 1, line.data() + line.size(), code);
                (void) ptr;
                if (parse_ec != std::errc{}) return fail(proxy_error(boost::system::errc::protocol_error));
                if (code < 200 || code >= 300)
                    return fail(proxy_error(boost::system::errc::permission_denied));
                adopt();
            }
        };
    }

    // Connects through the proxy to target_host:target_port and adopts the tunnel in the stream. The stream must be
    // created with the same target host and port (they are the SNI and the name the certificate is checked against)
    // and its mode (plain, implicit_tls or starttls) is applied by async_adopt as for a direct connection.
    inline void async_connect_proxy(const std::shared_ptr<tcp_stream>& stream, std::string target_host,
        const uint16_t target_port, proxy_options proxy, tcp_stream::connect_cb_t callback = {}) {
        if (!stream) {
            if (callback) {
                asio::post(asio::system_executor{}, [cb = std::move(callback)]() mutable {
                    cb(asio::error::invalid_argument, {});
                });
            }
            return;
        }
        if (proxy.kind == proxy_kind::none) {
            stream->async_connect(std::move(target_host), target_port, std::move(callback));
            return;
        }
        const auto operation = std::make_shared<proxy_detail::proxy_connector>(
            stream, std::move(target_host), target_port, std::move(proxy), std::move(callback));
        asio::post(stream->get_executor(), [operation] { operation->start(); });
    }
}

#endif //ASHPRENGER_STREAM_PROXY_HPP