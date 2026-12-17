// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Asynchronous TCP stream with TLS (implicit or STARTTLS) on Boost.Asio.
//
// An asynchronous TCP stream with TLS (implicit or by STARTTLS).
//
// Threads: every operation of the stream runs on its own strand, so the io_context may be run by several threads.
// The callbacks are called on that strand and never from inside of the call that has started the operation.
// The read buffer (available, take, consume) and the information about TLS are meant to be used from the callbacks.

#ifndef ASHPRENGER_STREAM_TCP_STREAM_HPP
#define ASHPRENGER_STREAM_TCP_STREAM_HPP

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <openssl/objects.h>

#include "tls.hpp"

namespace ashprenger::streams {

    namespace asio = boost::asio;
    using tcp = asio::ip::tcp;

    using boost::system::error_code;

    class tcp_stream : public std::enable_shared_from_this<tcp_stream> {
    public:
        typedef std::function<void(const error_code&, const tcp::endpoint&)> connect_cb_t;
        typedef std::function<void(const error_code&, std::size_t)> transfer_cb_t;
        typedef std::function<void(const error_code&)> upgrade_cb_t;
        // A piece of the stream: the bytes are valid while the callback runs, nothing is kept between the calls
        typedef std::function<void(const error_code&, std::string_view)> chunk_cb_t;
        typedef std::function<void()> disconnect_cb_t;

        // The longest line async_read_until waits for; a longer one ends the connection with asio::error::message_size
        static constexpr std::size_t default_max_line = 16 * 1024 * 1024;
        // The upper limit of the read buffer (the data that has been read and not taken yet). More ends the
        // connection with asio::error::message_size: a peer cannot make this process hold an endless buffer
        static constexpr std::size_t default_max_buffer_size = 256 * 1024 * 1024;

        // The executor may be the one of an io_context, of a thread_pool or of anything else: the stream makes its
        // own strand on top of it and nothing of the stream depends on the type of the executor
        static std::shared_ptr<tcp_stream> create(asio::any_io_executor executor, std::string host, uint16_t port,
            tls_mode mode = tls_mode::implicit_tls, tls_options options = {});
        static std::shared_ptr<tcp_stream> create(asio::io_context& io_context, std::string host, uint16_t port,
            tls_mode mode = tls_mode::implicit_tls, tls_options options = {});
        virtual ~tcp_stream();

        // Resolves, connects and (for tls_mode::implicit_tls) makes the handshake. The callback gets
        // asio::error::timed_out if all of that takes longer than the connect timeout. A stream that is open is closed
        // first; the operations of the old connection end with an error and change nothing of the new one.
        void async_connect(const connect_cb_t& callback);
        // The same to another server of the list (several MX, two IMAP hosts, a new network): the new host is also the
        // name of the certificate (unless tls_options::expected_host is set) and what remote_endpoint() reports
        void async_connect(std::string host, uint16_t port, const connect_cb_t& callback);
        // A connection that is already open (SOCKS5, HTTP CONNECT, a domain socket, a test): TLS is started for
        // tls_mode::implicit_tls and everything else is as after async_connect. The socket must be bound to
        // get_executor(): asio::ip::tcp::socket{s->get_executor()}; the endpoint is what remote_endpoint() reports
        void async_adopt(tcp::socket socket, const tcp::endpoint& endpoint, const connect_cb_t& callback);
        // Also the limit of the handshake of async_upgrade_tls
        void set_connect_timeout(const std::chrono::steady_clock::duration timeout) { connect_timeout_ = timeout; }
        void set_max_line(const std::size_t size) { max_line_ = size; }
        void set_max_buffer_size(const std::size_t size) { max_buffer_size_ = size; }

        // Starts TLS on an open stream (tls_mode::starttls only). The read buffer must be empty: the bytes that were
        // read before the handshake are not encrypted.
        void async_upgrade_tls(const upgrade_cb_t& callback);

        // The data is kept alive until the writing is finished
        void async_write(std::shared_ptr<const std::string> data, const transfer_cb_t& callback);
        // The same without a copy: the bytes are written where they are, and owner keeps them alive until the
        // callback (a shared_ptr of the std::string, of a file mapping, of a buffer of a pool)
        void async_write(asio::const_buffer data, const transfer_cb_t& callback, std::shared_ptr<const void> owner = {});
        // Reads until the end of the stream (the connection is closed by the other side)
        void async_read_to_eof(const transfer_cb_t& callback);
        // The callback gets the size of the data up to the end of the delimiter. The end of the stream before the
        // delimiter is asio::error::eof; what has come is not lost - it stays in the buffer, and available() tells how
        // much it is (the size of the callback says nothing about it then)
        void async_read_until(std::string_view delim, const transfer_cb_t& callback);
        // Until there are at least size bytes in the buffer; the callback gets size
        void async_read_exactly(std::size_t size, const transfer_cb_t& callback);
        // Up to size bytes (64 KiB if 0) as they come, straight from the socket: nothing is added to the read buffer,
        // so a 50-MB attachment is not held in memory. The next read is started by the user when it is ready for more,
        // which is the backpressure: a file is written as fast as the disk takes it, not as fast as the network brings it
        void async_read_some(std::size_t size, const chunk_cb_t& callback);
        // Closes the stream (TLS is closed politely, but not longer than two seconds)
        void disconnect();
        // The same, and the callback is called once the socket is closed: when the farewell is over, or at once when
        // there is nothing to close. It is called exactly once, also for a stream that is not connected
        void async_disconnect(const disconnect_cb_t& callback = {});

        [[nodiscard]] bool connected() const { return connected_; }
        [[nodiscard]] bool tls_active() const { return tls_up_; }
        // The strand of the stream: the callbacks are called on it. A user of the stream may put its own handlers
        // (timers, posts) on it to work with its state without a lock.
        [[nodiscard]] asio::any_io_executor get_executor() const { return strand_; }
        // The address of this side of the connection (e.g. for the EHLO of SMTP); empty if there is no connection
        [[nodiscard]] std::optional<tcp::endpoint> local_endpoint() const {
            error_code ec;
            tcp::endpoint endpoint;
            if (ssl_stream_) endpoint = ssl_stream_->lowest_layer().local_endpoint(ec);
            else if (socket_) endpoint = socket_->local_endpoint(ec);
            else return std::nullopt;
            if (ec) return std::nullopt;
            return endpoint;
        }
        [[nodiscard]] tls_mode mode() const { return mode_; }
        // The address of the other side of the connection (after Happy Eyeballs it is the one that has won); empty
        // without a connection
        [[nodiscard]] std::optional<tcp::endpoint> remote_endpoint() const { return remote_; }

        // The data that has been read and not taken yet
        [[nodiscard]] std::size_t available() const { return read_buffer_.size(); }
        // Removes the first size bytes (not more than available()) from the buffer and returns them: fewer bytes than
        // asked for mean that the rest has not been read yet - wait for async_read_exactly if all of them are needed
        std::string take(std::size_t size);
        // The same, but nothing at all when available() is less than size
        [[nodiscard]] std::optional<std::string> take_exactly(std::size_t size);
        // Drops the first size bytes; fewer than that are dropped if the buffer is shorter
        void consume(const std::size_t size) { read_buffer_.consume(std::min(size, read_buffer_.size())); }

        // The connection with TLS; empty without it
        [[nodiscard]] std::string tls_version() const;
        [[nodiscard]] std::string cipher() const;
        [[nodiscard]] std::optional<certificate_info> peer_certificate() const;
        // Why the certificate has not been accepted by the last handshake
        [[nodiscard]] std::optional<tls_failure> last_tls_failure() const;
        // The channel bindings for SASL (SCRAM-...-PLUS): "tls-server-end-point" (RFC 5929) and "tls-exporter"
        // (RFC 9266, TLS 1.3 only); bytes, empty if there are none
        [[nodiscard]] std::string channel_binding_server_end_point() const;
        [[nodiscard]] std::string channel_binding_exporter() const;

    protected:
        using ssl_stream_t = asio::ssl::stream<tcp::socket>;
        using strand_t = asio::strand<asio::any_io_executor>;

        // The context of TLS lives as long as the stream: the roots are loaded once and the sessions are resumed
        struct tls_context {
            asio::ssl::context context {asio::ssl::context::tls_client};
            SSL_SESSION* session {nullptr};     // the last session given by the server, for a fast reconnection
            bool keep_sessions {true};          // false after a certificate that has been accepted only once
            ~tls_context() { if (session) SSL_SESSION_free(session); }
        };

        // What the check of the certificate has found during one handshake
        struct verify_state {
            bool failed {false};
            bool reverify {false};      // S7: a CRL was fetched from a CDP and the chain must be checked again
            long error {X509_V_OK};
            X509* certificate {nullptr};
            ~verify_state() { if (certificate) X509_free(certificate); }
        };

        // Happy Eyeballs (RFC 8305): the addresses are tried one after another, the next one starts if the previous
        // one has not answered in 250 ms; the first that connects wins
        struct race {
            explicit race(const strand_t& strand) : stagger(strand) {}
            std::vector<tcp::endpoint> endpoints;
            std::size_t next {0};
            std::size_t running {0};
            std::vector<std::shared_ptr<tcp::socket>> sockets;
            asio::steady_timer stagger;
            bool done {false};
            std::function<void(const error_code&, const std::shared_ptr<tcp::socket>&, const tcp::endpoint&)> finish;
        };

        // One operation that has a time limit: the callback is called once, by the result or by the timer
        struct timed_operation {
            timed_operation(connect_cb_t cb, const strand_t& strand) : callback(std::move(cb)), timer(strand) {}
            connect_cb_t callback;
            asio::steady_timer timer;
            bool done {false};
        };

        // The end of async_read_until: the delimiter, or the end of the patience for a line that never ends
        struct line_end {
            using iterator = asio::buffers_iterator<asio::streambuf::const_buffers_type>;
            using result_type = std::pair<iterator, bool>;
            std::shared_ptr<const std::string> delim;
            std::size_t limit;
            std::shared_ptr<bool> overflow;
            // How many bytes of the line before `begin` have already been searched (Asio passes start_pos, not the
            // beginning of the buffer, to the condition)
            std::shared_ptr<std::size_t> scanned;

            result_type operator()(iterator begin, iterator end) const {
                const auto prefix = *scanned;
                const auto found = std::search(begin, end, delim->begin(), delim->end());
                if (found != end) {
                    const auto line_size = prefix + static_cast<std::size_t>(found - begin) + delim->size();
                    if (line_size > limit) {
                        *overflow = true;
                        return {end, true};
                    }
                    return {found + static_cast<std::ptrdiff_t>(delim->size()), true};
                }
                const auto available = prefix + static_cast<std::size_t>(end - begin);
                if (available > limit) {
                    *overflow = true;
                    return {end, true};
                }
                // The delimiter may begin at the end of what has been read
                const auto keep = delim->empty()
                    ? std::ptrdiff_t {0}
                    : std::min<std::ptrdiff_t>(end - begin, static_cast<std::ptrdiff_t>(delim->size()) - 1);
                *scanned = available - static_cast<std::size_t>(keep);
                return {end - keep, false};
            }
        };

        // The end of async_read_to_eof: the end of the stream, or the moment the buffer has grown too much. One byte
        // past the limit is allowed - only then the end of the stream and the end of the memory are told apart.
        struct buffer_limit {
            typedef std::size_t result_type;

            std::size_t limit;

            std::size_t operator()(const error_code& ec, const std::size_t bytes) const {
                if (ec) return 0;                                   // the error is the answer of the read
                if (bytes > limit) return 0;
                return std::min<std::size_t>(limit + 1 - bytes, 64 * 1024);
            }
        };

        // What a transfer is: a write never touches the read buffer, and a piece (read_some) goes straight to the user
        enum class op_kind { write, read_to_eof, read_until, read_exactly, read_some };

        strand_t strand_;
        std::string host_;
        uint16_t port_;
        const tls_mode mode_;
        const tls_options options_;
        tcp::resolver resolver_;
        std::chrono::steady_clock::duration connect_timeout_ {std::chrono::seconds(30)};
        std::size_t max_line_ {default_max_line};
        std::size_t max_buffer_size_ {default_max_buffer_size};

        asio::streambuf read_buffer_;
        std::optional<tcp::socket> socket_;             // without TLS
        std::shared_ptr<ssl_stream_t> ssl_stream_;      // with TLS
        std::shared_ptr<tls_context> tls_;
        std::shared_ptr<race> race_;
        std::optional<tcp::endpoint> remote_;           // what remote_endpoint() reports

        // One reading at a time: two of them would take the bytes of each other, and the answer of a server would
        // become a mixture of two answers. A write may run together with a reading (and only one at a time as well).
        bool reading_ {false};
        bool writing_ {false};

        // Every connection (and every closing) has a new number: the handlers of an older one change nothing
        std::atomic<std::uint64_t> generation_ {0};
        std::atomic<bool> connected_ {false};
        std::atomic<bool> tls_up_ {false};
        // The last handshake has found the certificate revoked (tls_options::check_revocation)
        std::atomic<bool> revoked_ {false};

        mutable std::mutex failure_mutex_;
        std::optional<tls_failure> failure_;

        tcp_stream(asio::any_io_executor executor, std::string host, uint16_t port, tls_mode mode, tls_options options);

        void start_connect(const connect_cb_t& callback);
        void connect_endpoints(std::uint64_t generation, const tcp::resolver::results_type& results, const connect_cb_t& done);
        void start_attempt(const std::shared_ptr<race>& current);
        void connected_socket(std::uint64_t generation, tcp::socket socket, const tcp::endpoint& endpoint, const connect_cb_t& done);
        void start_upgrade(const upgrade_cb_t& callback);

        error_code prepare_tls();
        void handshake(std::uint64_t generation, const upgrade_cb_t& done);
        error_code check_certificate(const verify_state& state);
        error_code reverify_certificate();
        // The failed check of the certificate: a revocation error is never forgiven, another one may be accepted by
        // a trusted fingerprint or by on_untrusted (the session is not kept then)
        error_code handle_verify_failure(const error_code& reason, const std::string& text, long verify_error, X509* failed, X509* leaf);
        // revoked: the check of the revocation has found the certificate in a list of the revoked ones
        void set_failure(const error_code& error, const std::string& reason, X509* certificate, bool revoked = false);

        bool check_connected(const transfer_cb_t& callback);
        void on_transfer(std::uint64_t generation, error_code ec, std::size_t bytes, op_kind kind, const transfer_cb_t& callback);
        void on_chunk(std::uint64_t generation, error_code ec, std::size_t bytes, const std::string& data, const chunk_cb_t& callback);
        // False (and the callback has got asio::error::already_started) when another reading/writing is running
        bool begin_read(const transfer_cb_t& callback);
        bool begin_read(const chunk_cb_t& callback);
        bool begin_write(const transfer_cb_t& callback);
        // Closes the sockets of this connection and keeps what has been read: the end of the stream is the answer
        void stop_connection();
        void close_now();
        void shutdown_now(const disconnect_cb_t& closed = {});

        template <typename F> void with_stream(F&& f) {
            if (ssl_stream_) f(*ssl_stream_);
            else f(*socket_);
        }

        static int on_new_session(SSL* ssl, SSL_SESSION* session);
        // The place of tls_context in SSL_CTX (the app data of SSL_CTX belongs to Boost.Asio)
        static int context_index() {
            static const int index = SSL_CTX_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr);
            return index;
        }
        static bool is_ip_address(const std::string& host) {
            error_code ec;
            (void)asio::ip::make_address(host, ec);
            return !ec;
        }
    };

    // ------------------------------------------------------------------ creation
    inline tcp_stream::tcp_stream(asio::any_io_executor executor, std::string host, const uint16_t port, const tls_mode mode, tls_options options)
        : strand_(asio::make_strand(executor)),
        host_(std::move(host)),
        port_(port),
        mode_(mode),
        options_(std::move(options)),
        resolver_(strand_) {}

    inline std::shared_ptr<tcp_stream> tcp_stream::create(asio::any_io_executor executor, std::string host, const uint16_t port,
        const tls_mode mode, tls_options options) {
        return std::shared_ptr<tcp_stream>(new tcp_stream(std::move(executor), std::move(host), port, mode, std::move(options)));
    }

    inline std::shared_ptr<tcp_stream> tcp_stream::create(asio::io_context& io_context, std::string host, const uint16_t port,
        const tls_mode mode, tls_options options) {
        return create(io_context.get_executor(), std::move(host), port, mode, std::move(options));
    }

    // Nothing is waiting any more (every handler keeps the stream alive): the sockets are just closed
    inline tcp_stream::~tcp_stream() {
        close_now();
    }

    // ------------------------------------------------------------------ connection
    inline void tcp_stream::async_connect(const connect_cb_t& callback) {
        asio::dispatch(strand_, [this, self = shared_from_this(), callback] { start_connect(callback); });
    }

    inline void tcp_stream::async_connect(std::string host, const uint16_t port, const connect_cb_t& callback) {
        asio::dispatch(strand_, [this, self = shared_from_this(), host = std::move(host), port, callback]() mutable {
            // The new host is what the certificate is checked against and what the resolver asks for
            host_ = std::move(host);
            port_ = port;
            start_connect(callback);
        });
    }

    inline void tcp_stream::async_adopt(tcp::socket socket, const tcp::endpoint& endpoint, const connect_cb_t& callback) {
        asio::dispatch(strand_, [this, self = shared_from_this(), socket = std::move(socket), endpoint, callback]() mutable {
            shutdown_now();
            const std::uint64_t generation = generation_;
            {
                std::lock_guard lock(failure_mutex_);
                failure_.reset();
            }
            const auto finish = [executor = strand_, callback](const error_code& ec, const tcp::endpoint& where) {
                if (callback) asio::post(executor, [callback, ec, where] { callback(ec, where); });
            };
            if (!socket.is_open()) return finish(asio::error::bad_descriptor, endpoint);
            // The handlers of the socket must run on the strand of the stream, as all of them here do
            if (socket.get_executor() != asio::any_io_executor(strand_)) {
                error_code ignored;
                socket.close(ignored);      // NOLINT(*-unused-return-value)
                return finish(asio::error::invalid_argument, endpoint);
            }
            connected_socket(generation, std::move(socket), endpoint, finish);
        });
    }

    inline void tcp_stream::start_connect(const connect_cb_t& callback) {
        shutdown_now();
        const std::uint64_t generation = generation_;
        {
            std::lock_guard lock(failure_mutex_);
            failure_.reset();
        }

        const auto operation = std::make_shared<timed_operation>(callback, strand_);
        const connect_cb_t guarded = [operation](const error_code& ec, const tcp::endpoint& endpoint) {
            if (operation->done) return;
            operation->done = true;
            operation->timer.cancel();
            if (operation->callback) operation->callback(ec, endpoint);
        };

        operation->timer.expires_after(connect_timeout_);
        operation->timer.async_wait([this, self = shared_from_this(), operation, generation](const error_code& ec) {
            if (ec || operation->done) return;
            operation->done = true;
            if (generation == generation_) close_now();     // the pending operations end with an error nobody waits for
            if (operation->callback) operation->callback(asio::error::timed_out, tcp::endpoint());
        });

        resolver_.async_resolve(host_, std::to_string(port_),
            [this, self = shared_from_this(), generation, guarded](const error_code& ec, const tcp::resolver::results_type& results) {
                if (generation != generation_) return guarded(asio::error::operation_aborted, {});
                if (ec) return guarded(ec, {});
                connect_endpoints(generation, results, guarded);
            });
    }

    inline void tcp_stream::connect_endpoints(const std::uint64_t generation, const tcp::resolver::results_type& results, const connect_cb_t& done) {
        // The addresses of the two families take turns, beginning with the family of the first one (RFC 8305)
        std::vector<tcp::endpoint> first, second;
        for (const auto& entry : results) {
            const auto& endpoint = entry.endpoint();
            if (first.empty() || endpoint.protocol() == first.front().protocol()) first.push_back(endpoint);
            else second.push_back(endpoint);
        }

        const auto current = std::make_shared<race>(strand_);
        for (std::size_t i = 0; i < std::max(first.size(), second.size()); ++i) {
            if (i < first.size()) current->endpoints.push_back(first[i]);
            if (i < second.size()) current->endpoints.push_back(second[i]);
        }
        if (current->endpoints.empty()) return done(asio::error::host_not_found, {});

        current->finish = [this, generation, done](const error_code& ec, const std::shared_ptr<tcp::socket>& socket, const tcp::endpoint& endpoint) {
            race_.reset();
            if (generation != generation_) return done(asio::error::operation_aborted, {});
            if (ec) return done(ec, {});
            connected_socket(generation, std::move(*socket), endpoint, done);
        };
        race_ = current;
        start_attempt(current);
    }

    inline void tcp_stream::start_attempt(const std::shared_ptr<race>& current) {
        if (current->done || current->next >= current->endpoints.size()) return;
        const auto endpoint = current->endpoints[current->next++];
        const auto socket = std::make_shared<tcp::socket>(strand_);
        current->sockets.push_back(socket);
        ++current->running;

        socket->async_connect(endpoint, [this, self = shared_from_this(), current, socket, endpoint](const error_code& ec) {
            --current->running;
            if (current->done) return;
            if (!ec) {
                current->done = true;
                current->stagger.cancel();
                error_code ignored;
                for (const auto& other : current->sockets)
                    if (other != socket) other->close(ignored);    // NOLINT(*-unused-return-value)
                current->finish({}, socket, endpoint);
                return;
            }
            if (current->next < current->endpoints.size()) {
                start_attempt(current);     // this one has failed: the next one at once
            } else if (current->running == 0) {
                current->done = true;
                current->stagger.cancel();
                current->finish(ec, nullptr, {});
            }
        });

        current->stagger.expires_after(std::chrono::milliseconds(250));
        current->stagger.async_wait([this, self = shared_from_this(), current](const error_code& ec) {
            if (!ec) start_attempt(current);
        });
    }

    inline void tcp_stream::connected_socket(const std::uint64_t generation, tcp::socket socket, const tcp::endpoint& endpoint, const connect_cb_t& done) {
        remote_ = endpoint;
        if (mode_ != tls_mode::implicit_tls) {
            socket_.emplace(std::move(socket));
            connected_ = true;
            return done({}, endpoint);
        }

        if (const auto ec = prepare_tls()) {
            error_code ignored;
            socket.close(ignored);      // NOLINT(*-unused-return-value)
            remote_.reset();
            return done(ec, endpoint);
        }
        ssl_stream_ = std::make_shared<ssl_stream_t>(std::move(socket), tls_->context);
        // Connected only after the handshake: nothing may be written before it
        handshake(generation, [done, endpoint](const error_code& ec) { done(ec, endpoint); });
    }

    inline void tcp_stream::async_upgrade_tls(const upgrade_cb_t& callback) {
        asio::dispatch(strand_, [this, self = shared_from_this(), callback] { start_upgrade(callback); });
    }

    inline void tcp_stream::start_upgrade(const upgrade_cb_t& callback) {
        const auto fail = [this, callback](const error_code& ec) {
            if (callback) asio::post(strand_, [callback, ec] { callback(ec); });
        };
        if (mode_ != tls_mode::starttls) return fail(asio::error::operation_not_supported);
        if (!connected_ || !socket_) return fail(asio::error::not_connected);
        if (ssl_stream_) return fail(asio::error::already_open);
        if (read_buffer_.size() > 0) return fail(asio::error::invalid_argument);
        if (const auto ec = prepare_tls()) return fail(ec);

        const std::uint64_t generation = generation_;
        const auto operation = std::make_shared<timed_operation>(
            [callback](const error_code& ec, const tcp::endpoint&) {
                if (callback) callback(ec);
            }, strand_);

        operation->timer.expires_after(connect_timeout_);
        operation->timer.async_wait([this, self = shared_from_this(), operation, generation](const error_code& ec) {
            if (ec || operation->done) return;
            operation->done = true;
            if (generation == generation_) close_now();
            if (operation->callback) operation->callback(asio::error::timed_out, {});
        });

        ssl_stream_ = std::make_shared<ssl_stream_t>(std::move(*socket_), tls_->context);
        socket_.reset();
        handshake(generation, [operation](const error_code& ec) {
            if (operation->done) return;
            operation->done = true;
            operation->timer.cancel();
            if (operation->callback) operation->callback(ec, {});
        });
    }

    // ------------------------------------------------------------------ TLS
    inline error_code tcp_stream::prepare_tls() {
        if (tls_) return {};
        try {
            const auto created = std::make_shared<tls_context>();
            auto& context = created->context;
            SSL_CTX* native = context.native_handle();

            context.set_options(asio::ssl::context::default_workarounds | asio::ssl::context::no_sslv2 |
                asio::ssl::context::no_sslv3 | asio::ssl::context::no_tlsv1 | asio::ssl::context::no_tlsv1_1 |
                asio::ssl::context::no_compression);
            SSL_CTX_set_min_proto_version(native, options_.min_version == tls_version::tls1_3 ? TLS1_3_VERSION : TLS1_2_VERSION);
            if (!options_.ciphers.empty() && SSL_CTX_set_cipher_list(native, options_.ciphers.c_str()) != 1)
                return asio::error::invalid_argument;
            if (!options_.ciphersuites.empty() && SSL_CTX_set_ciphersuites(native, options_.ciphersuites.c_str()) != 1)
                return asio::error::invalid_argument;

            if (options_.check_revocation && options_.crl_file.empty()) return asio::error::invalid_argument;
            if (!options_.verify && (options_.check_revocation || options_.check_crl_distribution_points || options_.check_ocsp))
                return asio::error::invalid_argument;

            if (options_.verify) {
                // The flags of the check belong to the store: the shared store of the system is used as it is, and a
                // store of its own only when something is added to it or a check is asked for
                const bool shared = options_.use_system_store && options_.ca_file.empty() && options_.ca_path.empty() &&
                    !options_.check_revocation && !options_.check_crl_distribution_points;
                if (shared) {
                    // The shared store of the system, loaded once for the whole program
                    if (X509_STORE* store = tls_detail::system_store()) {
                        X509_STORE_up_ref(store);
                        SSL_CTX_set_cert_store(native, store);
                    }
                } else {
                    if (options_.use_system_store) tls_detail::copy_system_roots(SSL_CTX_get_cert_store(native));
                    if (!options_.ca_file.empty()) context.load_verify_file(options_.ca_file);
                    if (!options_.ca_path.empty()) context.add_verify_path(options_.ca_path);
                }
                if (options_.check_revocation) {
                    // The parsed files are cached; a changed file is read again
                    if (!tls_detail::add_crls(SSL_CTX_get_cert_store(native), options_.crl_file))
                        return asio::error::invalid_argument;
                }
                if (options_.check_revocation || options_.check_crl_distribution_points) {
                    // The certificate of the server; the issuers of the chain are not checked (no X509_V_FLAG_CRL_CHECK_ALL)
                    X509_STORE_set_flags(SSL_CTX_get_cert_store(native), X509_V_FLAG_CRL_CHECK);
                }
                context.set_verify_mode(asio::ssl::verify_peer);
            } else
                context.set_verify_mode(asio::ssl::verify_none);

            if (!options_.client_cert.empty()) {
                if (!options_.client_key_password.empty()) {
                    const std::string password = options_.client_key_password;
                    context.set_password_callback([password](std::size_t, asio::ssl::context::password_purpose) { return password; });
                }
                context.use_certificate_chain_file(options_.client_cert);
                context.use_private_key_file(options_.client_key.empty() ? options_.client_cert : options_.client_key, asio::ssl::context::pem);
            }

            SSL_CTX_set_ex_data(native, context_index(), created.get());
            SSL_CTX_set_session_cache_mode(native, SSL_SESS_CACHE_CLIENT | SSL_SESS_CACHE_NO_INTERNAL_STORE);
            SSL_CTX_sess_set_new_cb(native, &tcp_stream::on_new_session);
            tls_ = created;
        } catch (const boost::system::system_error& e) {
            return e.code();
        }
        return {};
    }

    inline int tcp_stream::on_new_session(SSL* ssl, SSL_SESSION* session) {
        auto* context = static_cast<tls_context*>(SSL_CTX_get_ex_data(SSL_get_SSL_CTX(ssl), context_index()));
        if (!context || !context->keep_sessions) return 0;
        if (context->session) SSL_SESSION_free(context->session);
        context->session = session;
        return 1;       // the session is kept by the context
    }

    inline void tcp_stream::handshake(const std::uint64_t generation, const upgrade_cb_t& done) {
        SSL* ssl = ssl_stream_->native_handle();
        const std::string& name = options_.expected_host.empty() ? host_ : options_.expected_host;
        const bool ip = is_ip_address(name);
        // SNI is a name, never an address (RFC 6066)
        if (!ip) SSL_set_tlsext_host_name(ssl, name.c_str());
        if (options_.check_ocsp && options_.ocsp_stapling) SSL_set_tlsext_status_type(ssl, TLSEXT_STATUSTYPE_ocsp);

        const auto state = std::make_shared<verify_state>();
        if (options_.verify) {
            // The name (or the address) is checked by OpenSSL together with the chain
            if (ip) X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), name.c_str());
            else {
                SSL_set_hostflags(ssl, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
                SSL_set1_host(ssl, name.c_str());
            }
            // With trusted fingerprints or a question to the user the handshake goes on, the decision is made after it;
            // a missing CRL of a CDP is fetched during the check and the chain is checked again after the handshake
            const bool may_accept = !options_.trusted_sha256.empty() || static_cast<bool>(options_.on_untrusted);
            const bool cdp = options_.check_crl_distribution_points;
            const auto revocation_timeout = options_.revocation_timeout;
            const bool allow_local_urls = options_.allow_local_urls;
            ssl_stream_->set_verify_callback([state, may_accept, cdp, revocation_timeout, allow_local_urls](const bool preverified, asio::ssl::verify_context& context) {
                if (preverified) return true;
                X509_STORE_CTX* native = context.native_handle();
                if (!state->failed) {
                    state->failed = true;
                    state->error = X509_STORE_CTX_get_error(native);
                    if (X509* cert = X509_STORE_CTX_get_current_cert(native)) {
                        X509_up_ref(cert);
                        state->certificate = cert;
                    }
                }
                if (cdp && (state->error == X509_V_ERR_UNABLE_TO_GET_CRL || state->error == X509_V_ERR_UNABLE_TO_GET_CRL_ISSUER)) {
                    X509* current = X509_STORE_CTX_get_current_cert(native);
                    X509_STORE* store = X509_STORE_CTX_get0_store(native);
                    if (current && store && tls_detail::fetch_crls_for_certificate(current, store, revocation_timeout, allow_local_urls)) {
                        state->reverify = true;
                        return true;
                    }
                }
                return may_accept || state->reverify;
            });
        }

        tls_->keep_sessions = true;
        revoked_ = false;
        if (tls_->session) SSL_set_session(ssl, tls_->session);

        ssl_stream_->async_handshake(asio::ssl::stream_base::client,
            [this, self = shared_from_this(), generation, state, done](const error_code& ec) {
                if (generation != generation_) return done(asio::error::operation_aborted);
                error_code result = ec;
                if (ec && state->failed) {
                    result = make_error_code(tls_detail::from_verify_error(state->error));
                    const bool revoked = state->error == X509_V_ERR_CERT_REVOKED;
                    if (revoked) revoked_ = true;
                    set_failure(result, X509_verify_cert_error_string(state->error), state->certificate, revoked);
                } else if (!ec)
                    result = check_certificate(*state);
                if (result) {
                    close_now();
                    return done(result);
                }
                tls_up_ = true;
                connected_ = true;
                done({});
            });
    }

    // After a handshake: the failed check may be forgiven (trusted fingerprint, the user), the pins must match
    inline error_code tcp_stream::check_certificate(const verify_state& state) {
        SSL* ssl = ssl_stream_->native_handle();
        X509* leaf = tls_detail::peer_certificate(ssl);
        error_code result;

        if (options_.verify && state.failed && !state.reverify) {
            const auto reason = make_error_code(tls_detail::from_verify_error(state.error));
            X509* failed = state.certificate ? state.certificate : leaf;
            result = handle_verify_failure(reason, X509_verify_cert_error_string(state.error), state.error, failed, leaf);
        }
        if (!result && state.reverify) result = reverify_certificate();

        if (!result && options_.check_ocsp) {
            const auto chain = SSL_get_peer_cert_chain(ssl);
            X509_STORE* store = SSL_CTX_get_cert_store(SSL_get_SSL_CTX(ssl));
            bool revoked = false;
            std::string reason;
            if (!tls_detail::verify_ocsp_server(ssl, leaf, chain, store, options_, revoked, reason)) {
                revoked_ = revoked;
                result = make_error_code(tls_errc::certificate_invalid);
                set_failure(result, reason, leaf, revoked);
            }
        }

        if (!result && !options_.pinned_spki_sha256.empty()) {
            bool pinned = leaf && tls_detail::contains_fingerprint(options_.pinned_spki_sha256, tls_detail::spki_sha256(leaf));
            if (const auto chain = SSL_get_peer_cert_chain(ssl))
                for (int i = 0; !pinned && i < sk_X509_num(chain); ++i)
                    pinned = tls_detail::contains_fingerprint(options_.pinned_spki_sha256, tls_detail::spki_sha256(sk_X509_value(chain, i)));
            if (!pinned) {
                result = make_error_code(tls_errc::certificate_pin_mismatch);
                set_failure(result, "the key is not pinned", leaf);
            }
        }

        if (leaf) X509_free(leaf);
        return result;
    }

    // S7: the chain check after the CRLs of the CRL Distribution Points have been added to the store
    inline error_code tcp_stream::reverify_certificate() {
        SSL* ssl = ssl_stream_->native_handle();
        X509* leaf = tls_detail::peer_certificate(ssl);
        if (!leaf) {
            const auto error = make_error_code(tls_errc::certificate_invalid);
            return handle_verify_failure(error, "there is no certificate of the server", X509_V_OK, nullptr, nullptr);
        }

        const std::string& name = options_.expected_host.empty() ? host_ : options_.expected_host;
        const bool host_ok = is_ip_address(name)
            ? X509_check_ip_asc(leaf, name.c_str(), 0) == 1
            : X509_check_host(leaf, name.data(), name.size(), X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS, nullptr) == 1;
        if (!host_ok) {
            const auto error = make_error_code(tls_errc::certificate_name_mismatch);
            const auto result = handle_verify_failure(error, "the certificate belongs to another server",
                X509_V_ERR_HOSTNAME_MISMATCH, leaf, leaf);
            X509_free(leaf);
            return result;
        }

        STACK_OF(X509)* untrusted = sk_X509_new_null();
        if (const auto chain = SSL_get_peer_cert_chain(ssl))
            for (int i = 0; i < sk_X509_num(chain); ++i) {
                X509* certificate = sk_X509_value(chain, i);
                if (certificate && X509_cmp(certificate, leaf) != 0) sk_X509_push(untrusted, certificate);
            }
        X509_STORE* store = SSL_CTX_get_cert_store(SSL_get_SSL_CTX(ssl));
        X509_STORE_CTX* context = X509_STORE_CTX_new();
        error_code result;
        if (!context || !store || X509_STORE_CTX_init(context, store, leaf, untrusted) != 1) {
            result = handle_verify_failure(make_error_code(tls_errc::certificate_invalid),
                "the certificate chain cannot be checked again", X509_V_OK, leaf, leaf);
        } else {
            const X509_VERIFY_PARAM* defaults = X509_STORE_CTX_get0_param(context);
            const int default_depth = X509_VERIFY_PARAM_get_depth(defaults);
            const unsigned long default_flags = X509_VERIFY_PARAM_get_flags(defaults);
            X509_VERIFY_PARAM* params = X509_VERIFY_PARAM_new();
            if (!params || X509_VERIFY_PARAM_set1(params, SSL_get0_param(ssl)) != 1) {
                if (params) X509_VERIFY_PARAM_free(params);
                result = handle_verify_failure(make_error_code(tls_errc::certificate_invalid),
                    "the certificate chain cannot be checked again", X509_V_OK, leaf, leaf);
            } else {
                if (X509_VERIFY_PARAM_get_depth(params) < 0)
                    X509_VERIFY_PARAM_set_depth(params, default_depth > 0 ? default_depth : 100);
                X509_VERIFY_PARAM_set_flags(params, default_flags | X509_V_FLAG_CRL_CHECK);
                X509_STORE_CTX_set0_param(context, params);
                if (X509_STORE_CTX_set_purpose(context, X509_PURPOSE_SSL_SERVER) != 1) {
                    result = handle_verify_failure(make_error_code(tls_errc::certificate_invalid),
                        "the certificate chain cannot be checked again", X509_V_OK, leaf, leaf);
                } else if (X509_verify_cert(context) != 1) {
                    const long error = X509_STORE_CTX_get_error(context);
                    X509* failed = X509_STORE_CTX_get_current_cert(context);
                    if (!failed) failed = leaf;
                    result = handle_verify_failure(make_error_code(tls_detail::from_verify_error(error)),
                        X509_verify_cert_error_string(error), error, failed, leaf);
                }
            }
        }
        if (context) X509_STORE_CTX_free(context);
        sk_X509_free(untrusted);
        X509_free(leaf);
        return result;
    }

    inline error_code tcp_stream::handle_verify_failure(const error_code& reason, const std::string& text,
        const long verify_error, X509* failed, X509* leaf) {
        if (tls_detail::is_revocation_error(verify_error)) {
            // Not forgiven, neither by a trusted fingerprint nor by the user: the key is known to be in the wrong hands
            // or the check could not be done. Only x509 says the certificate is actually revoked.
            const bool revoked = verify_error == X509_V_ERR_CERT_REVOKED;
            if (revoked) revoked_ = true;
            set_failure(reason, text, failed, revoked);
            return reason;
        }
        if (leaf && tls_detail::contains_fingerprint(options_.trusted_sha256, tls_detail::describe(leaf).sha256)) {
            // accepted by the user once before
            return {};
        }
        if (options_.on_untrusted && options_.on_untrusted(tls_detail::describe(failed), reason)) {
            // accepted for this connection only: the session is not kept for a later one
            tls_->keep_sessions = false;
            if (tls_->session) SSL_SESSION_free(tls_->session);
            tls_->session = nullptr;
            return {};
        }
        const auto result = options_.on_untrusted ? make_error_code(tls_errc::certificate_rejected) : reason;
        set_failure(result, text, failed);
        return result;
    }

    inline void tcp_stream::set_failure(const error_code& error, const std::string& reason, X509* certificate, const bool revoked) {
        std::lock_guard lock(failure_mutex_);
        failure_ = tls_failure{error, reason, tls_detail::describe(certificate)};
        failure_->certificate.revoked = revoked;
    }

    inline std::optional<tls_failure> tcp_stream::last_tls_failure() const {
        std::lock_guard lock(failure_mutex_);
        return failure_;
    }

    inline std::string tcp_stream::tls_version() const {
        if (!tls_up_ || !ssl_stream_) return {};
        return SSL_get_version(ssl_stream_->native_handle());
    }

    inline std::string tcp_stream::cipher() const {
        if (!tls_up_ || !ssl_stream_) return {};
        const char* name = SSL_get_cipher_name(ssl_stream_->native_handle());
        return name ? name : "";
    }

    inline std::optional<certificate_info> tcp_stream::peer_certificate() const {
        if (!tls_up_ || !ssl_stream_) return std::nullopt;
        X509* cert = tls_detail::peer_certificate(ssl_stream_->native_handle());
        if (!cert) return std::nullopt;
        auto info = tls_detail::describe(cert);
        X509_free(cert);
        // A property of the last handshake, not of the certificate: what the check of the revocation has found
        info.revoked = revoked_;
        return info;
    }

    inline std::string tcp_stream::channel_binding_server_end_point() const {
        if (!tls_up_ || !ssl_stream_) return {};
        X509* cert = tls_detail::peer_certificate(ssl_stream_->native_handle());
        if (!cert) return {};
        // The hash of the signature of the certificate; MD5 and SHA-1 are replaced by SHA-256 (RFC 5929)
        int digest_nid = NID_undef;
        OBJ_find_sigid_algs(X509_get_signature_nid(cert), &digest_nid, nullptr);
        const EVP_MD* digest = digest_nid == NID_undef || digest_nid == NID_md5 || digest_nid == NID_sha1
            ? EVP_sha256() : EVP_get_digestbynid(digest_nid);
        if (!digest) digest = EVP_sha256();
        unsigned char data[EVP_MAX_MD_SIZE];
        unsigned int length = 0;
        std::string result;
        if (X509_digest(cert, digest, data, &length) == 1) result.assign(reinterpret_cast<const char*>(data), length);
        X509_free(cert);
        return result;
    }

    inline std::string tcp_stream::channel_binding_exporter() const {
        if (!tls_up_ || !ssl_stream_) return {};
        SSL* ssl = ssl_stream_->native_handle();
        if (SSL_version(ssl) != TLS1_3_VERSION) return {};
        static constexpr char label[] = "EXPORTER-Channel-Binding";
        unsigned char data[32];
        if (SSL_export_keying_material(ssl, data, sizeof(data), label, sizeof(label) - 1, nullptr, 0, 0) != 1) return {};
        return {reinterpret_cast<const char*>(data), sizeof(data)};
    }

    // ------------------------------------------------------------------ reading and writing
    inline bool tcp_stream::check_connected(const transfer_cb_t& callback) {
        if (connected_ && (socket_ || ssl_stream_)) return true;
        if (callback) asio::post(strand_, [callback] { callback(asio::error::not_connected, 0); });
        return false;
    }

    inline bool tcp_stream::begin_read(const transfer_cb_t& callback) {
        if (!reading_) return reading_ = true;
        if (callback) asio::post(strand_, [callback] { callback(asio::error::already_started, 0); });
        return false;
    }

    inline bool tcp_stream::begin_read(const chunk_cb_t& callback) {
        if (!reading_) return reading_ = true;
        if (callback) asio::post(strand_, [callback] { callback(asio::error::already_started, {}); });
        return false;
    }

    inline bool tcp_stream::begin_write(const transfer_cb_t& callback) {
        if (!writing_) return writing_ = true;
        if (callback) asio::post(strand_, [callback] { callback(asio::error::already_started, 0); });
        return false;
    }

    inline void tcp_stream::on_transfer(const std::uint64_t generation, error_code ec, std::size_t bytes, const op_kind kind, const transfer_cb_t& callback) {
        const bool reading = kind != op_kind::write;
        // A handler of an old connection changes nothing of the current one, not even which operation is running
        const bool current = generation == generation_;
        if (current) {
            if (reading) reading_ = false;
            else writing_ = false;
        }
        // Many servers close without close_notify: that is the end of the stream, unless an exact size was awaited
        if (ec == asio::ssl::error::stream_truncated && kind != op_kind::read_exactly)
            ec = asio::error::eof;
        // A handler of an old connection must not report success: the buffer belongs to the new connection now
        if (!current && !ec) {
            ec = asio::error::operation_aborted;
            bytes = 0;
        }
        // The peer has sent more than the limit before the data was taken: that is not an answer to wait for, and the
        // memory of this process is not at its mercy. An answer that is cut off halfway is not an answer either, so the
        // buffer is dropped (by close_now) and the next connection starts with an empty one.
        const bool unbounded = kind == op_kind::read_to_eof || kind == op_kind::read_until;
        if (current && !ec && unbounded && read_buffer_.size() > max_buffer_size_) {
            close_now();
            if (callback) callback(asio::error::message_size, 0);
            return;
        }
        // First closed, then told: the callback may already connect again. The end of the stream is not a failure - what
        // has been read is the answer, so it stays in the buffer (async_read_to_eof is used exactly for that)
        if (ec && current) {
            if (reading && ec == asio::error::eof) stop_connection();
            else close_now();
        }
        if (callback) callback(ec, bytes);
    }

    // A piece goes straight to the user: it is not kept, and the buffer of the stream does not grow
    inline void tcp_stream::on_chunk(const std::uint64_t generation, error_code ec, const std::size_t bytes,
        const std::string& data, const chunk_cb_t& callback) {
        const bool current = generation == generation_;
        if (current) reading_ = false;
        if (ec == asio::ssl::error::stream_truncated) ec = asio::error::eof;
        if (!current && !ec) ec = asio::error::operation_aborted;
        if (ec && current) {
            if (ec == asio::error::eof) stop_connection();
            else close_now();
        }
        if (callback) callback(ec, ec ? std::string_view() : std::string_view(data.data(), bytes));
    }

    inline void tcp_stream::async_write(std::shared_ptr<const std::string> data, const transfer_cb_t& callback) {
        asio::dispatch(strand_, [this, self = shared_from_this(), data = std::move(data), callback] {
            // The callback is called once, also for what is not a transfer at all
            if (!data) {
                if (callback) asio::post(strand_, [callback] { callback(asio::error::invalid_argument, 0); });
                return;
            }
            if (!check_connected(callback)) return;
            if (data->empty()) {
                if (!callback) return;
                if (writing_) {
                    asio::post(strand_, [callback] { callback(asio::error::already_started, 0); });
                    return;
                }
                writing_ = true;
                const std::uint64_t generation = generation_;
                asio::post(strand_, [this, self, callback, generation] {
                    if (generation != generation_) {
                        callback(asio::error::operation_aborted, 0);
                        return;
                    }
                    writing_ = false;
                    callback(error_code(), 0);
                });
                return;
            }
            if (!begin_write(callback)) return;
            const std::uint64_t generation = generation_;
            with_stream([&](auto& stream) {
                asio::async_write(stream, asio::buffer(*data), [this, self, data, generation, callback](const error_code& ec, const std::size_t bytes) {
                    on_transfer(generation, ec, bytes, op_kind::write, callback);
                });
            });
        });
    }

    // The same without a copy: the bytes are written where they are, and owner keeps them alive until the callback
    inline void tcp_stream::async_write(const asio::const_buffer data, const transfer_cb_t& callback, std::shared_ptr<const void> owner) {
        asio::dispatch(strand_, [this, self = shared_from_this(), data, owner = std::move(owner), callback] {
            if (!check_connected(callback) || !begin_write(callback)) return;
            const std::uint64_t generation = generation_;
            with_stream([&](auto& stream) {
                asio::async_write(stream, data, [this, self, owner, generation, callback](const error_code& ec, const std::size_t bytes) {
                    on_transfer(generation, ec, bytes, op_kind::write, callback);
                });
            });
        });
    }

    inline void tcp_stream::async_read_to_eof(const transfer_cb_t& callback) {
        asio::dispatch(strand_, [this, self = shared_from_this(), callback] {
            if (!check_connected(callback) || !begin_read(callback)) return;
            const std::uint64_t generation = generation_;
            // The end of the stream is wanted, but the memory of the process is not: the buffer is limited as well
            const buffer_limit condition {max_buffer_size_};
            with_stream([&](auto& stream) {
                asio::async_read(stream, read_buffer_, condition,
                    [this, self, generation, callback](const error_code& ec, const std::size_t bytes) {
                        on_transfer(generation, ec, bytes, op_kind::read_to_eof, callback);
                    });
            });
        });
    }

    inline void tcp_stream::async_read_until(const std::string_view delim, const transfer_cb_t& callback) {
        auto text = std::make_shared<const std::string>(delim);
        asio::dispatch(strand_, [this, self = shared_from_this(), text, callback] {
            if (!check_connected(callback) || !begin_read(callback)) return;
            const std::uint64_t generation = generation_;
            const auto overflow = std::make_shared<bool>(false);
            const auto scanned = std::make_shared<std::size_t>(0);
            const line_end condition {text, max_line_, overflow, scanned};
            with_stream([&](auto& stream) {
                asio::async_read_until(stream, read_buffer_, condition,
                    [this, self, generation, overflow, callback](const error_code& ec, const std::size_t bytes) {
                        if (!ec && *overflow) on_transfer(generation, asio::error::message_size, 0, op_kind::read_until, callback);
                        else on_transfer(generation, ec, bytes, op_kind::read_until, callback);
                    });
            });
        });
    }

    inline void tcp_stream::async_read_exactly(const std::size_t size, const transfer_cb_t& callback) {
        asio::dispatch(strand_, [this, self = shared_from_this(), size, callback] {
            if (!check_connected(callback)) return;
            // One reading at a time, also for the paths that finish without reading from the socket
            if (!begin_read(callback)) return;
            // A size that came from the network is not a reason to allocate the memory it asks for
            if (size > max_buffer_size_) {
                if (!callback) {
                    reading_ = false;
                    return;
                }
                const std::uint64_t generation = generation_;
                asio::post(strand_, [this, self, callback, generation] {
                    if (generation != generation_) {
                        callback(asio::error::operation_aborted, 0);
                        return;
                    }
                    reading_ = false;
                    callback(asio::error::message_size, 0);
                });
                return;
            }
            // Everything that is needed has been read already
            if (read_buffer_.size() >= size) {
                if (!callback) {
                    reading_ = false;
                    return;
                }
                const std::uint64_t generation = generation_;
                asio::post(strand_, [this, self, callback, size, generation] {
                    if (generation != generation_) {
                        callback(asio::error::operation_aborted, 0);
                        return;
                    }
                    reading_ = false;
                    callback(error_code(), size);
                });
                return;
            }
            const std::uint64_t generation = generation_;
            with_stream([&](auto& stream) {
                asio::async_read(stream, read_buffer_, asio::transfer_exactly(size - read_buffer_.size()),
                    [this, self, generation, size, callback](const error_code& ec, const std::size_t bytes) {
                        // The callback always gets the size that has been asked for
                        on_transfer(generation, ec, ec ? bytes : size, op_kind::read_exactly, callback);
                    });
            });
        });
    }

    inline void tcp_stream::async_read_some(const std::size_t size, const chunk_cb_t& callback) {
        asio::dispatch(strand_, [this, self = shared_from_this(), size, callback] {
            if (!connected_ || !(socket_ || ssl_stream_)) {
                if (callback) asio::post(strand_, [callback] { callback(asio::error::not_connected, {}); });
                return;
            }
            if (!begin_read(callback)) return;
            const auto default_size = max_buffer_size_ != 0 && max_buffer_size_ < 64 * 1024
                ? max_buffer_size_ : std::size_t {64 * 1024};
            const auto wanted = size ? size : default_size;
            if (wanted > max_buffer_size_) {
                if (!callback) {
                    reading_ = false;
                    return;
                }
                const std::uint64_t generation = generation_;
                asio::post(strand_, [this, self, callback, generation] {
                    if (generation != generation_) {
                        callback(asio::error::operation_aborted, {});
                        return;
                    }
                    reading_ = false;
                    callback(asio::error::message_size, {});
                });
                return;
            }
            // std::string and not a std::vector: the bytes are handed to the user as a string_view and appended to a
            // std::string without a conversion. The buffer is made only after the state and the size have been checked.
            std::shared_ptr<std::string> piece;
            try {
                piece = std::make_shared<std::string>(wanted, '\0');
            } catch (...) {
                reading_ = false;
                throw;
            }
            const std::uint64_t generation = generation_;
            with_stream([&](auto& stream) {
                stream.async_read_some(asio::buffer(*piece),
                    [this, self, generation, piece, callback](const error_code& ec, const std::size_t bytes) {
                        on_chunk(generation, ec, bytes, *piece, callback);
                    });
            });
        });
    }

    inline std::string tcp_stream::take(const std::size_t size) {
        const auto count = std::min(size, read_buffer_.size());
        const auto begin = asio::buffers_begin(read_buffer_.data());
        std::string result(begin, begin + static_cast<std::ptrdiff_t>(count));
        read_buffer_.consume(count);
        return result;
    }

    inline std::optional<std::string> tcp_stream::take_exactly(const std::size_t size) {
        if (read_buffer_.size() < size) return std::nullopt;
        return take(size);
    }

    // ------------------------------------------------------------------ closing
    inline void tcp_stream::disconnect() {
        connected_ = false;     // at once: the next operations are refused
        asio::dispatch(strand_, [this, self = shared_from_this()] { shutdown_now(); });
    }

    // Closes the stream; TLS says goodbye (close_notify) in the background, at most for two seconds
    inline void tcp_stream::async_disconnect(const disconnect_cb_t& callback) {
        connected_ = false;     // at once: the next operations are refused
        asio::dispatch(strand_, [this, self = shared_from_this(), callback] { shutdown_now(callback); });
    }

    // Closes the sockets at once, without the farewell of TLS; what has been read stays in the buffer
    inline void tcp_stream::stop_connection() {
        ++generation_;
        connected_ = false;
        tls_up_ = false;
        reading_ = false;       // the handlers of the old connection are refused by the number, they change nothing
        writing_ = false;
        error_code ec;
        resolver_.cancel();
        if (race_) {
            race_->done = true;
            race_->stagger.cancel();
            for (const auto& socket : race_->sockets) socket->close(ec);    // NOLINT(*-unused-return-value)
            race_.reset();
        }
        if (ssl_stream_) {
            ssl_stream_->lowest_layer().close(ec);      // NOLINT(*-unused-return-value)
            ssl_stream_.reset();
        }
        if (socket_) {
            socket_->close(ec);                         // NOLINT(*-unused-return-value)
            socket_.reset();
        }
        remote_.reset();
    }

    // Closes everything at once, without the farewell of TLS
    inline void tcp_stream::close_now() {
        stop_connection();
        read_buffer_.consume(read_buffer_.size());      // nothing of this connection is read by the next one
    }

    // Closes the stream; TLS says goodbye (close_notify) in the background, at most for two seconds
    inline void tcp_stream::shutdown_now(const disconnect_cb_t& closed) {
        // The callback of async_disconnect is called once: by the farewell or by the timer, whichever comes first
        const auto once = std::make_shared<std::atomic<bool>>(false);
        const disconnect_cb_t finish = [closed, once] {
            if (closed && !once->exchange(true)) closed();
        };

        if (!ssl_stream_ || !tls_up_) {
            close_now();
            if (closed) asio::post(strand_, finish);
            return;
        }

        const auto stream = ssl_stream_;
        const auto context = tls_;      // the context lives until the farewell is over
        ssl_stream_.reset();
        close_now();                    // a new number, the buffer is cleared; the socket of `stream` is still open

        error_code ec;
        stream->lowest_layer().cancel(ec);      // NOLINT(*-unused-return-value): the pending reading ends first
        const auto timer = std::make_shared<asio::steady_timer>(strand_, std::chrono::seconds(2));
        asio::post(strand_, [stream, context, timer, finish] {
            stream->async_shutdown([stream, context, timer, finish](const error_code&) {
                timer->cancel();
                error_code ignored;
                stream->lowest_layer().close(ignored);  // NOLINT(*-unused-return-value)
                finish();
            });
            timer->async_wait([stream, finish](const error_code& wait_ec) {
                if (wait_ec) return;
                error_code ignored;
                stream->lowest_layer().close(ignored);  // NOLINT(*-unused-return-value)
                finish();
            });
        });
    }
}

#endif //ASHPRENGER_STREAM_TCP_STREAM_HPP