// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// The asynchronous TCP/TLS stream of the library (links a single target: ashprenger::streams).
//
// The demo needs no network and no mail server: it connects to a port of this machine where nothing listens, so the
// connection is refused at once. What is shown is the API a protocol implementation uses: the modes of TLS, the
// connect with a timeout, the asynchronous write and the read up to a delimiter, and the refusal of an upgrade in the
// mode that has no TLS.

#include <ashprenger/streams.hpp>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>

namespace asio = boost::asio;
using namespace ashprenger::streams;

namespace {
    const char* const mode_name(const tls_mode mode) {
        switch (mode) {
            case tls_mode::plain: return "plain";
            case tls_mode::implicit_tls: return "implicit TLS";
            case tls_mode::starttls: return "STARTTLS";
        }
        return "unknown";
    }

    const char* const version_name(const tls_version version) {
        return version == tls_version::tls1_2 ? "TLS 1.2" : "TLS 1.3";
    }
}

int main() {
    asio::io_context ioc;

    // The settings of TLS: a user that accepts a certificate with a made-up issuer would add its sha256 to the list;
    // the checking itself stays on, so nothing is accepted silently.
    tls_options options;
    options.min_version = tls_version::tls1_3;
    options.expected_host = "imap.example.org";  // the name of the certificate, when the host is an address

    // The stream is made by a factory: the caller keeps a shared_ptr and the callbacks of one stream are serialized.
    // The port 1 of the loopback interface has no listener, so the connect fails as soon as the system says so.
    const auto stream = tcp_stream::create(ioc, "127.0.0.1", 1, tls_mode::implicit_tls, options);
    stream->set_connect_timeout(std::chrono::seconds(3));
    stream->set_max_line(64 * 1024);

    std::cout << "mode: " << mode_name(stream->mode()) << ", the lowest version: " << version_name(options.min_version)
        << ", the longest line of this stream: " << 64 * 1024 << " (the default is "
        << tcp_stream::default_max_line << ")\n";

    // The callback is called on the strand of the stream; the stream itself decides about the address, the timeout
    // and the handshake, so the handler sees either a ready TLS connection or the reason why there is none.
    stream->async_connect([stream](const boost::system::error_code& ec, const asio::ip::tcp::endpoint&) {
        if (ec) {
            // The address is what the caller asked for: the endpoint of the callback is meaningless without a connection
            std::cout << "the connect to 127.0.0.1:1 has failed as expected: " << ec.message() << '\n';
            return;
        }

        std::cout << "connected: " << stream->tls_version() << ", " << stream->cipher() << '\n';

        // The data is kept alive until the writing is finished; a protocol sends its command here
        stream->async_write(std::make_shared<const std::string>("NOOP\r\n"),
            [stream](const boost::system::error_code& write_ec, std::size_t written) {
                if (write_ec) {
                    std::cout << "the write has failed: " << write_ec.message() << '\n';
                    stream->disconnect();
                    return;
                }
                std::cout << written << " bytes are written, the answer of the server is awaited\n";

                // The callback gets the size of the data up to the delimiter, the data waits in the buffer
                stream->async_read_until("\r\n", [stream](const boost::system::error_code& read_ec, std::size_t size) {
                    if (read_ec) {
                        std::cout << "the read has failed: " << read_ec.message() << '\n';
                        stream->disconnect();
                        return;
                    }
                    std::cout << "the answer: " << stream->take(size) << '\n';
                    stream->disconnect();
                });
            });
    });

    // A stream without TLS cannot be upgraded: the passwords of a plain connection stay readable, so the library
    // refuses it instead of pretending to be secure. The same call works after a successful connect in STARTTLS mode.
    const auto plain = tcp_stream::create(ioc, "127.0.0.1", 1, tls_mode::plain);
    plain->async_upgrade_tls([](const boost::system::error_code& ec) {
        std::cout << "the upgrade of a plain stream is refused with "
            << (ec == asio::error::operation_not_supported ? "operation_not_supported" : ec.message()) << '\n';
    });

    ioc.run();
    return 0;
}