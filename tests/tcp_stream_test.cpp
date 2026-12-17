// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// The tests of the TCP stream. Everything runs on the loopback: no network, no external server, no TLS certificate
// comes from anywhere but this file. Every test has its own io_context and its own watchdog, so a test that hangs
// fails instead of hanging the whole run. Returns 0 if everything has passed.

#include <ashprenger/streams.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/ssl.hpp>
#include <boost/asio/thread_pool.hpp>
#include <openssl/x509v3.h>

namespace {
    using namespace ashprenger::streams;
    namespace asio = boost::asio;
    using tcp = asio::ip::tcp;
    using boost::system::error_code;

    using socket_ptr = std::shared_ptr<tcp::socket>;

    int failures = 0;

    void check(const bool condition, const std::string& name) {
        if (!condition) {
            ++failures;
            std::cout << "FAIL  " << name << std::endl;
        }
    }

    // One test: its own io_context, its own watchdog. finish() ends the test, the watchdog ends a test that hangs
    class fixture {
    public:
        explicit fixture(std::string name) : name_(std::move(name)), watchdog_(context_) {
            watchdog_.expires_after(std::chrono::seconds(10));
            watchdog_.async_wait([this](const error_code& ec) {
                if (ec) return;
                timed_out_ = true;
                context_.stop();
            });
        }

        asio::io_context& io() { return context_; }

        void finish() {
            watchdog_.cancel();
            context_.stop();
        }

        void run() {
            context_.run();
            if (timed_out_) check(false, name_ + ": no answer in 10 seconds");
        }

    private:
        std::string name_;
        asio::io_context context_;
        asio::steady_timer watchdog_;
        bool timed_out_ {false};
    };

    // A server on the loopback: every test decides what the other side of the connection does
    class loopback {
    public:
        explicit loopback(asio::io_context& io)
            : acceptor_(io, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0)) {}

        [[nodiscard]] uint16_t port() const { return acceptor_.local_endpoint().port(); }

        void serve(std::function<void(tcp::socket)> handler) {
            auto socket = std::make_shared<tcp::socket>(acceptor_.get_executor());
            acceptor_.async_accept(*socket, [socket, handler = std::move(handler)](const error_code& ec) {
                if (!ec) handler(std::move(*socket));
            });
        }

    private:
        tcp::acceptor acceptor_;
    };

    // The data is written as is; the socket stays open until the writing is over and nobody else holds it
    void send(socket_ptr socket, std::string_view data) {
        auto text = std::make_shared<const std::string>(data);
        asio::async_write(*socket, asio::buffer(*text), [socket, text](const error_code&, std::size_t) {});
    }

    // The same, and the end of the stream follows the data
    void send_and_close(socket_ptr socket, std::string_view data) {
        auto text = std::make_shared<const std::string>(data);
        asio::async_write(*socket, asio::buffer(*text), [socket, text](const error_code&, std::size_t) {
            error_code ignored;
            socket->shutdown(tcp::socket::shutdown_send, ignored);     // NOLINT(*-unused-return-value)
        });
    }

    socket_ptr accept_one(tcp::socket socket) {
        return std::make_shared<tcp::socket>(std::move(socket));
    }

    // A timer after the callbacks of the stream: what has to be true by then is checked there
    void later(asio::io_context& io, std::function<void()> what) {
        auto timer = std::make_shared<asio::steady_timer>(io, std::chrono::seconds(1));
        timer->async_wait([timer, what = std::move(what)](const error_code& ec) {
            if (!ec) what();
        });
    }

    // ---- TLS: the certificates of the tests are made here. There is no file of a certificate to download and no
    // server to reach: a CA of the test signs the certificate of a server of the test

    // The PEM text in a file of its own, removed with the object: tls_options takes the CA and the lists of the
    // revoked certificates as files
    class temporary_file {
    public:
        explicit temporary_file(std::string text) {
            static std::atomic<unsigned long long> counter {0};
            std::error_code ec;
            const auto base = std::filesystem::temp_directory_path(ec);
            if (ec) return;
            for (int attempt = 0; attempt < 100 && directory_.empty(); ++attempt) {
                const auto stamp = static_cast<unsigned long long>(
                    std::chrono::steady_clock::now().time_since_epoch().count());
                const auto candidate = base / ("ashprenger_tcp_stream_" + std::to_string(stamp) + "_" +
                    std::to_string(counter.fetch_add(1)));
                std::error_code create_ec;
                if (std::filesystem::create_directory(candidate, create_ec)) directory_ = candidate.string();
            }
            if (directory_.empty()) return;
            path_ = (std::filesystem::path(directory_) / "pem").string();
            std::ofstream(path_, std::ios::binary) << text;
        }

        ~temporary_file() {
            if (!directory_.empty()) std::filesystem::remove_all(directory_);     // NOLINT(*-unused-return-value)
        }

        temporary_file(const temporary_file&) = delete;
        temporary_file& operator=(const temporary_file&) = delete;

        [[nodiscard]] const std::string& path() const { return path_; }

    private:
        std::string directory_;
        std::string path_;
    };

    std::string to_pem(X509* certificate) {
        std::string text;
        if (BIO* bio = BIO_new(BIO_s_mem())) {
            PEM_write_bio_X509(bio, certificate);
            char* data = nullptr;
            const long size = BIO_get_mem_data(bio, &data);
            if (size > 0) text.assign(data, static_cast<std::size_t>(size));
            BIO_free(bio);
        }
        return text;
    }

    std::string to_pem(EVP_PKEY* key) {
        std::string text;
        if (BIO* bio = BIO_new(BIO_s_mem())) {
            PEM_write_bio_PrivateKey(bio, key, nullptr, nullptr, 0, nullptr, nullptr);
            char* data = nullptr;
            const long size = BIO_get_mem_data(bio, &data);
            if (size > 0) text.assign(data, static_cast<std::size_t>(size));
            BIO_free(bio);
        }
        return text;
    }

    // The time that many seconds from now, in the text of a date OpenSSL fills itself
    ASN1_TIME* time_from_now(const long offset) {
        return ASN1_TIME_set(nullptr, std::time(nullptr) + offset);
    }

    // The validity from a minute ago to a day ahead: a clock that is a little off is no reason for a failure
    void set_validity(X509* certificate) {
        if (ASN1_TIME* from = time_from_now(-60)) {
            X509_set1_notBefore(certificate, from);     // NOLINT(*-unused-return-value)
            ASN1_TIME_free(from);
        }
        if (ASN1_TIME* to = time_from_now(24 * 60 * 60)) {
            X509_set1_notAfter(certificate, to);        // NOLINT(*-unused-return-value)
            ASN1_TIME_free(to);
        }
    }

    void add_extension(X509* certificate, const int nid, const std::string& value, X509* issuer) {
        X509V3_CTX context;
        X509V3_set_ctx(&context, issuer, certificate, nullptr, nullptr, 0);
        if (X509_EXTENSION* extension = X509V3_EXT_conf_nid(nullptr, &context, nid, value.c_str())) {
            X509_add_ext(certificate, extension, -1);   // NOLINT(*-unused-return-value)
            X509_EXTENSION_free(extension);
        }
    }

    // The key and the PEM text of a certificate: everything an asio::ssl::context needs to become a server
    struct certificate_and_key {
        std::string certificate;
        std::string key;
    };


    // The CA of the tests: the certificate of the server is signed by it, and tls_options::ca_file trusts it
    struct test_ca {
        std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key {nullptr, &EVP_PKEY_free};
        std::unique_ptr<X509, decltype(&X509_free)> certificate {nullptr, &X509_free};

        [[nodiscard]] std::string pem() const { return to_pem(certificate.get()); }
    };

    test_ca make_ca() {
        test_ca ca;
        ca.key.reset(EVP_EC_gen("P-256"));
        ca.certificate.reset(X509_new());
        X509_set_version(ca.certificate.get(), 2);
        ASN1_INTEGER_set(X509_get_serialNumber(ca.certificate.get()), 1);
        set_validity(ca.certificate.get());
        X509_set_pubkey(ca.certificate.get(), ca.key.get());
        X509_NAME* name = X509_get_subject_name(ca.certificate.get());
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
            reinterpret_cast<const unsigned char*>("ashprenger test CA"), -1, -1, 0);
        X509_set_issuer_name(ca.certificate.get(), name);
        add_extension(ca.certificate.get(), NID_basic_constraints, "critical,CA:TRUE", ca.certificate.get());
        add_extension(ca.certificate.get(), NID_key_usage, "critical,keyCertSign,cRLSign", ca.certificate.get());
        X509_sign(ca.certificate.get(), ca.key.get(), EVP_sha256());
        return ca;
    }

    // The certificate of a server for that name, signed by the CA; without a CA it is signed by itself. cdp_url and
    // ocsp_url add the CRL Distribution Points and the AIA OCSP extensions of S7.
    certificate_and_key make_certificate(test_ca* ca, const std::string& name, const long serial,
        const std::string& cdp_url = {}, const std::string& ocsp_url = {}) {
        std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(EVP_EC_gen("P-256"), &EVP_PKEY_free);
        std::unique_ptr<X509, decltype(&X509_free)> certificate(X509_new(), &X509_free);
        X509_set_version(certificate.get(), 2);
        ASN1_INTEGER_set(X509_get_serialNumber(certificate.get()), serial);
        set_validity(certificate.get());
        X509_set_pubkey(certificate.get(), key.get());
        X509_NAME* subject = X509_get_subject_name(certificate.get());
        X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC,
            reinterpret_cast<const unsigned char*>(name.c_str()), -1, -1, 0);
        X509* issuer = ca ? ca->certificate.get() : certificate.get();
        X509_set_issuer_name(certificate.get(), X509_get_subject_name(issuer));
        add_extension(certificate.get(), NID_subject_alt_name, "DNS:" + name, issuer);
        add_extension(certificate.get(), NID_basic_constraints, "critical,CA:FALSE", issuer);
        add_extension(certificate.get(), NID_ext_key_usage, "serverAuth", issuer);
        if (!cdp_url.empty()) add_extension(certificate.get(), NID_crl_distribution_points, "URI:" + cdp_url, issuer);
        if (!ocsp_url.empty()) add_extension(certificate.get(), NID_info_access, "OCSP;URI:" + ocsp_url, issuer);
        X509_sign(certificate.get(), ca ? ca->key.get() : key.get(), EVP_sha256());
        return {to_pem(certificate.get()), to_pem(key.get())};
    }


    // The list of the revoked certificates of the CA, naming the serial: the PEM text that tls_options::crl_file reads
    std::string make_crl(test_ca& ca, const long serial) {
        std::unique_ptr<X509_CRL, decltype(&X509_CRL_free)> crl(X509_CRL_new(), &X509_CRL_free);
        X509_CRL_set_version(crl.get(), 1);
        X509_CRL_set_issuer_name(crl.get(), X509_get_subject_name(ca.certificate.get()));
        if (ASN1_TIME* last = time_from_now(-60)) {
            X509_CRL_set1_lastUpdate(crl.get(), last);      // NOLINT(*-unused-return-value)
            ASN1_TIME_free(last);
        }
        if (ASN1_TIME* next = time_from_now(24 * 60 * 60)) {
            X509_CRL_set1_nextUpdate(crl.get(), next);      // NOLINT(*-unused-return-value)
            ASN1_TIME_free(next);
        }
        X509_REVOKED* revoked = X509_REVOKED_new();
        if (ASN1_INTEGER* number = ASN1_INTEGER_new()) {
            ASN1_INTEGER_set(number, serial);
            X509_REVOKED_set_serialNumber(revoked, number);     // NOLINT(*-unused-return-value)
            ASN1_INTEGER_free(number);
        }
        if (ASN1_TIME* when = time_from_now(-60)) {
            X509_REVOKED_set_revocationDate(revoked, when);     // NOLINT(*-unused-return-value)
            ASN1_TIME_free(when);
        }
        X509_CRL_add0_revoked(crl.get(), revoked);
        X509_CRL_sort(crl.get());
        X509_CRL_sign(crl.get(), ca.key.get(), EVP_sha256());

        std::string text;
        if (BIO* bio = BIO_new(BIO_s_mem())) {
            PEM_write_bio_X509_CRL(bio, crl.get());
            char* data = nullptr;
            const long size = BIO_get_mem_data(bio, &data);
            if (size > 0) text.assign(data, static_cast<std::size_t>(size));
            BIO_free(bio);
        }
        return text;
    }


    // S7: a good OCSP response signed by the CA of the test (DER)
    std::string make_ocsp_response(test_ca& ca, const certificate_and_key& identity, const EVP_MD* digest = EVP_sha1()) {
        std::unique_ptr<X509, decltype(&X509_free)> leaf(nullptr, &X509_free);
        if (BIO* bio = BIO_new_mem_buf(identity.certificate.data(), static_cast<int>(identity.certificate.size()))) {
            leaf.reset(PEM_read_bio_X509(bio, nullptr, nullptr, nullptr));
            BIO_free(bio);
        }
        if (!leaf) return {};
        OCSP_BASICRESP* basic = OCSP_BASICRESP_new();
        if (!basic) return {};
        bool ok = false;
        if (OCSP_CERTID* id = OCSP_cert_to_id(digest, leaf.get(), ca.certificate.get())) {
            ASN1_TIME* this_update = time_from_now(-60);
            ASN1_TIME* next_update = time_from_now(3600);
            if (OCSP_basic_add1_status(basic, id, V_OCSP_CERTSTATUS_GOOD, 0, nullptr, this_update, next_update)
                && OCSP_basic_add1_cert(basic, ca.certificate.get())
                && OCSP_basic_sign(basic, ca.certificate.get(), ca.key.get(), EVP_sha256(), nullptr, 0))
                ok = true;
            OCSP_CERTID_free(id);
            ASN1_TIME_free(this_update);
            ASN1_TIME_free(next_update);
        }
        if (!ok) {
            OCSP_BASICRESP_free(basic);
            return {};
        }
        OCSP_RESPONSE* response = OCSP_response_create(OCSP_RESPONSE_STATUS_SUCCESSFUL, basic);
        if (!response) {
            OCSP_BASICRESP_free(basic);
            return {};
        }
        std::string der;
        if (const int size = i2d_OCSP_RESPONSE(response, nullptr); size > 0) {
            der.assign(static_cast<std::size_t>(size), '\0');
            auto* cursor = reinterpret_cast<unsigned char*>(der.data());
            i2d_OCSP_RESPONSE(response, &cursor);
        }
        OCSP_RESPONSE_free(response);
        return der;
    }

    // A server that speaks TLS: it completes the handshake and then says nothing, which is all the client checks. The
    // connection stays open until the server is destroyed, so a test never races with its own close
    class tls_server {
    public:
        using ssl_socket = asio::ssl::stream<tcp::socket>;

        tls_server(asio::io_context& io, const certificate_and_key& identity, std::string ocsp_response = {})
            : acceptor_(io, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0)),
              context_(asio::ssl::context::tls_server) {
            context_.set_options(asio::ssl::context::default_workarounds | asio::ssl::context::no_sslv2 |
                asio::ssl::context::no_sslv3 | asio::ssl::context::no_tlsv1 |
                asio::ssl::context::no_tlsv1_1 | asio::ssl::context::no_compression);
            context_.use_certificate(asio::buffer(identity.certificate), asio::ssl::context::pem);
            context_.use_private_key(asio::buffer(identity.key), asio::ssl::context::pem);
            if (!ocsp_response.empty()) {
                ocsp_ = std::make_shared<const std::string>(std::move(ocsp_response));
                SSL_CTX_set_tlsext_status_cb(context_.native_handle(), &tls_server::ocsp_status);
                SSL_CTX_set_tlsext_status_arg(context_.native_handle(), this);
            }
        }

        static int ocsp_status(SSL* ssl, void* arg) {
            const auto* server = static_cast<const tls_server*>(arg);
            if (!server || !server->ocsp_ || server->ocsp_->empty()) return SSL_TLSEXT_ERR_NOACK;
            auto* data = static_cast<unsigned char*>(OPENSSL_malloc(server->ocsp_->size()));
            if (!data) return SSL_TLSEXT_ERR_ALERT_FATAL;
            std::memcpy(data, server->ocsp_->data(), server->ocsp_->size());
            if (SSL_set_tlsext_status_ocsp_resp(ssl, data, static_cast<int>(server->ocsp_->size())) != 1) {
                OPENSSL_free(data);
                return SSL_TLSEXT_ERR_ALERT_FATAL;
            }
            return SSL_TLSEXT_ERR_OK;
        }

        [[nodiscard]] uint16_t port() const { return acceptor_.local_endpoint().port(); }

        // The handshake of the next connection; its error (if any) is the business of the client's test
        void accept() {
            waiting_.push_back(std::make_shared<ssl_socket>(acceptor_.get_executor(), context_));
            if (!accepting_) start();    // one accept at a time: the acceptor queues them itself, but the order is clearer
        }

    private:
        void start() {
            const auto socket = waiting_.front();
            accepting_ = true;
            acceptor_.async_accept(socket->next_layer(), [this, socket](const error_code& ec) {
                accepting_ = false;
                waiting_.pop_front();
                if (!ec) {
                    connections_.push_back(socket);
                    socket->async_handshake(asio::ssl::stream_base::server, [socket](const error_code&) {});
                }
                if (!waiting_.empty()) start();
            });
        }

        tcp::acceptor acceptor_;
        asio::ssl::context context_;
        std::shared_ptr<const std::string> ocsp_;
        std::deque<std::shared_ptr<ssl_socket>> waiting_;         // the connections that are not accepted yet
        std::vector<std::shared_ptr<ssl_socket>> connections_;    // kept open until the end of the test
        bool accepting_ {false};
    };


    // ---- the tests

    // S1: a line longer than set_max_line() ends the reading with message_size, not with a buffer of any size
    void test_max_line() {
        fixture test("max_line");
        loopback server(test.io());
        server.serve([](tcp::socket socket) {
            send(accept_one(std::move(socket)), std::string(4096, 'a'));     // no delimiter at all
        });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->set_max_line(64);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "max_line: connect");
            if (ec) return test.finish();
            stream->async_read_until("\r\n", [&](const error_code& read_ec, std::size_t) {
                check(read_ec == asio::error::message_size, "max_line: a long line is message_size");
                test.finish();
            });
        });
        test.run();
    }

    // S1: the limit applies to a complete line with its delimiter too, also when both lines arrive in one read
    void test_max_line_with_delimiter() {
        fixture test("max_line with delimiter");
        loopback server(test.io());
        server.serve([](tcp::socket socket) {
            // The first line is exactly 64 bytes with CRLF, the second is 65 bytes with CRLF
            const std::string data = std::string(62, 'a') + "\r\n" + std::string(63, 'a') + "\r\n";
            send(accept_one(std::move(socket)), data);
        });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->set_max_line(64);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "max_line delimiter: connect");
            if (ec) return test.finish();
            stream->async_read_until("\r\n", [&](const error_code& first_ec, const std::size_t first_size) {
                check(!first_ec && first_size == 64, "max_line delimiter: a line of exactly the limit is read");
                stream->consume(first_size);
                stream->async_read_until("\r\n", [&](const error_code& second_ec, std::size_t) {
                    check(second_ec == asio::error::message_size,
                        "max_line delimiter: a line longer than the limit is message_size");
                    test.finish();
                });
            });
        });
        test.run();
    }

    // S3: the end of the stream in the middle of an exact read is eof, and what has come is kept
    void test_eof_in_the_middle() {
        fixture test("read_exactly");
        loopback server(test.io());
        server.serve([](tcp::socket socket) { send_and_close(accept_one(std::move(socket)), "abc"); });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "read_exactly: connect");
            if (ec) return test.finish();
            stream->async_read_exactly(10, [&](const error_code& read_ec, const std::size_t bytes) {
                check(read_ec == asio::error::eof, "read_exactly: the end of the stream in the middle is eof");
                check(bytes == 3, "read_exactly: the bytes that have come are reported");
                check(stream->available() == 3, "read_exactly: what has come is kept");
                check(!stream->connected(), "read_exactly: the stream is closed");
                test.finish();
            });
        });
        test.run();
    }

    // S3: the end of the stream without the delimiter is eof, and the data is in the buffer
    void test_eof_before_delimiter() {
        fixture test("read_until eof");
        loopback server(test.io());
        server.serve([](tcp::socket socket) { send_and_close(accept_one(std::move(socket)), "hello"); });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "read_until eof: connect");
            if (ec) return test.finish();
            stream->async_read_until("\r\n", [&](const error_code& read_ec, const std::size_t bytes) {
                check(read_ec == asio::error::eof, "read_until eof: the end of the stream before the delimiter is eof");
                // The size of the callback is that of the last reading of Asio and says nothing on eof: the data is in
                // the buffer, and available() is the only count that can be trusted
                check(stream->available() == 5, "read_until eof: the data stays in the buffer");
                const auto line = stream->take_exactly(5);
                check(line.has_value() && *line == "hello", "read_until eof: the data is not lost");
                check(stream->available() == 0, "read_until eof: taken data leaves the buffer");
                check(bytes <= 5, "read_until eof: the size is never more than the data");
                test.finish();
            });
        });
        test.run();
    }

    // S3: take(), take_exactly() and consume() are the only way to see what has arrived
    void test_take_and_consume() {
        fixture test("take and consume");
        loopback server(test.io());
        server.serve([](tcp::socket socket) { send(accept_one(std::move(socket)), "0123456789"); });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "take: connect");
            if (ec) return test.finish();
            stream->async_read_exactly(10, [&](const error_code& read_ec, std::size_t) {
                check(!read_ec, "take: read_exactly");
                check(stream->available() == 10, "take: all the bytes are available");
                check(!stream->take_exactly(11).has_value(), "take: take_exactly refuses to take more than there is");
                check(stream->take(4) == "0123", "take: the beginning comes first");
                check(stream->available() == 6, "take: taken data leaves the buffer");
                check(stream->take(100) == "456789", "take: take() stops at what there is");
                check(stream->available() == 0, "take: the buffer is empty");
                check(stream->take_exactly(0).has_value(), "take: nothing is a valid request");
                stream->consume(5);
                check(stream->available() == 0, "take: consume() of an empty buffer consumes nothing");
                test.finish();
            });
        });
        test.run();
    }

    // One operation per direction: the second reading at the same time is already_started, and the first goes on
    void test_two_reads() {
        fixture test("two reads");
        loopback server(test.io());
        socket_ptr peer;
        server.serve([&peer](tcp::socket socket) { peer = accept_one(std::move(socket)); });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "two reads: connect");
            if (ec) return test.finish();
            stream->async_read_exactly(5, [&](const error_code& first_ec, std::size_t) {
                check(!first_ec, "two reads: the first reading is not disturbed");
                check(stream->take(5) == "world", "two reads: the first reading has got the data");
                test.finish();
            });
            stream->async_read_some(4, [&](const error_code& second_ec, std::string_view) {
                check(second_ec == asio::error::already_started, "two reads: the second reading is already_started");
                // The answer is sent when the server has surely taken the connection, and the first reading waits for it
                later(test.io(), [&] { send(peer, "world"); });
            });
        });
        test.run();
    }

    // The writing does not wait for the reading: both directions are separate
    void test_write_and_read() {
        fixture test("write and read");
        loopback server(test.io());
        server.serve([](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto data = std::make_shared<std::array<char, 8>>();
            // The echo is sent back as soon as there is something, not when the whole buffer is full
            asio::async_read(*peer, asio::buffer(*data), asio::transfer_at_least(1),
                [peer, data](const error_code& ec, const std::size_t bytes) {
                    if (!ec || ec == asio::error::eof) send_and_close(peer, std::string_view(data->data(), bytes));
                });
        });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "write and read: connect");
            if (ec) return test.finish();
            const auto text = std::make_shared<const std::string>("PING!");
            // The writing starts, and the reading of the answer starts before it has finished
            stream->async_write(asio::buffer(*text), [&, text](const error_code& write_ec, const std::size_t bytes) {
                check(!write_ec, "write and read: the write has no error");
                check(bytes == 5, "write and read: a const_buffer is written as is");
            });
            stream->async_read_exactly(5, [&](const error_code& read_ec, std::size_t) {
                check(!read_ec, "write and read: the answer is read");
                check(stream->take(5) == "PING!", "write and read: the answer is what has been written");
                test.finish();
            });
        });
        test.run();
    }

    // S1: the buffer of async_read_to_eof() stops at set_max_buffer_size() with message_size, and nothing of the
    // answer is kept: it is cut off halfway
    void test_read_to_eof_limit() {
        fixture test("read_to_eof limit");
        loopback server(test.io());
        server.serve([](tcp::socket socket) {
            send(accept_one(std::move(socket)), std::string(64 * 1024, 'x'));
        });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->set_max_buffer_size(1024);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "read_to_eof limit: connect");
            if (ec) return test.finish();
            stream->async_read_to_eof([&](const error_code& read_ec, std::size_t) {
                check(read_ec == asio::error::message_size, "read_to_eof limit: too much is message_size");
                check(stream->available() == 0, "read_to_eof limit: a cut off answer is dropped");
                check(!stream->connected(), "read_to_eof limit: the stream is closed");
                test.finish();
            });
        });
        test.run();
    }

    // S2: async_read_some() hands pieces over without growing the buffer
    void test_read_some() {
        fixture test("read_some");
        loopback server(test.io());
        server.serve([](tcp::socket socket) { send_and_close(accept_one(std::move(socket)), "abcdef"); });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "read_some: connect");
            if (ec) return test.finish();
            const auto collected = std::make_shared<std::string>();
            const auto next = std::make_shared<std::function<void(const error_code&, std::string_view)>>();
            *next = [&, collected, next](const error_code& read_ec, const std::string_view piece) {
                if (read_ec) {
                    check(read_ec == asio::error::eof, "read_some: only the end of the stream stops the reading");
                    check(*collected == "abcdef", "read_some: the pieces are all of the data");
                    check(stream->available() == 0, "read_some: nothing is kept in the buffer");
                    return test.finish();
                }
                check(piece.size() <= 4, "read_some: never more than what has been asked for");
                collected->append(piece);
                stream->async_read_some(4, *next);
            };
            stream->async_read_some(4, *next);
        });
        test.run();
    }

    // S4: async_disconnect() during async_connect() answers both once and leaves nothing connected
    void test_disconnect_during_connect() {
        fixture test("disconnect during connect");
        auto stream = tcp_stream::create(test.io(), "192.0.2.1", 143, tls_mode::plain);     // TEST-NET-1: no answer
        stream->set_connect_timeout(std::chrono::seconds(3));
        int connected_calls = 0, disconnected_calls = 0;
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            ++connected_calls;
            check(ec == asio::error::operation_aborted, "disconnect during connect: the connect is aborted");
        });
        stream->async_disconnect([&] {
            ++disconnected_calls;
            check(!stream->connected(), "disconnect during connect: nothing is connected");
        });
        later(test.io(), [&] {
            check(connected_calls == 1, "disconnect during connect: the connect is answered once");
            check(disconnected_calls == 1, "disconnect during connect: the disconnect is answered once");
            test.finish();
        });
        test.run();
    }

    // S4: async_disconnect() of a stream that has never been connected is answered once as well
    void test_disconnect_when_not_connected() {
        fixture test("disconnect alone");
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", 1, tls_mode::plain);
        stream->async_disconnect([&] {
            check(!stream->connected(), "disconnect alone: nothing is connected");
            test.finish();
        });
        test.run();
    }

    // S7 (a part of it): a buffer that has something in it is not thrown away by async_upgrade_tls(): the bytes
    // before the start of TLS may be a part of the protocol, so the upgrade is refused
    void test_upgrade_with_data() {
        fixture test("upgrade with data");
        loopback server(test.io());
        socket_ptr peer;
        server.serve([&peer](tcp::socket socket) {
            peer = accept_one(std::move(socket));
            send(peer, "HELLO");
        });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::starttls);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "upgrade with data: connect");
            if (ec) return test.finish();
            stream->async_read_until("LO", [&](const error_code& read_ec, std::size_t) {
                check(!read_ec, "upgrade with data: read_until");
                check(stream->available() == 5, "upgrade with data: the line stays in the buffer");
                stream->async_upgrade_tls([&](const error_code& upgrade_ec) {
                    check(upgrade_ec == asio::error::invalid_argument, "upgrade with data: a used buffer is refused");
                    check(stream->connected(), "upgrade with data: the connection is not touched by the refusal");
                    test.finish();
                });
            });
        });
        test.run();
    }

    // S7: the upgrade is refused for a mode that has no STARTTLS, and for a stream that is not connected: the modes
    // are told apart, as they are two different mistakes of the caller
    void test_upgrade_refusals() {
        fixture test("upgrade refusals");
        auto plain = tcp_stream::create(test.io(), "127.0.0.1", 1, tls_mode::plain);
        auto starttls = tcp_stream::create(test.io(), "127.0.0.1", 1, tls_mode::starttls);
        plain->async_upgrade_tls([&](const error_code& ec) {
            check(ec == asio::error::operation_not_supported, "upgrade refusals: plain mode has no STARTTLS");
            check(!plain->tls_active(), "upgrade refusals: the refusal starts no TLS");
            starttls->async_upgrade_tls([&](const error_code& second) {
                check(second == asio::error::not_connected, "upgrade refusals: nothing to upgrade without a connection");
                test.finish();
            });
        });
        test.run();
    }

    // S1: a size that came from the network is not a reason to allocate the memory it asks for
    void test_read_exactly_too_large() {
        fixture test("read_exactly too large");
        loopback server(test.io());
        socket_ptr peer;     // kept alive: the end of the stream would only confuse the test, the size is refused first
        server.serve([&peer](tcp::socket socket) { peer = accept_one(std::move(socket)); });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->set_max_buffer_size(64);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "read_exactly too large: connect");
            if (ec) return test.finish();
            stream->async_read_exactly(65, [&](const error_code& read_ec, std::size_t) {
                check(read_ec == asio::error::message_size, "read_exactly too large: message_size");
                check(stream->available() == 0, "read_exactly too large: nothing is allocated");
                check(stream->connected(), "read_exactly too large: the connection is not touched by the refusal");
                test.finish();
            });
        });
        test.run();
    }

    // TLS: a server that does not speak TLS at all fails the handshake of an implicit TLS connection instead of
    // being read as if it were plain text. No certificate is involved: the bytes are not TLS
    void test_tls_handshake_failure() {
        fixture test("tls handshake failure");
        loopback server(test.io());
        server.serve([](tcp::socket socket) {
            send_and_close(accept_one(std::move(socket)), "HTTP/1.1 400 Bad Request\r\n\r\n");
        });

        tls_options options;
        options.verify = false;     // there is no certificate to verify, and none is wanted
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(static_cast<bool>(ec), "tls handshake failure: the connect fails");
            check(!stream->connected(), "tls handshake failure: nothing is connected");
            check(!stream->tls_active(), "tls handshake failure: TLS is not up");
            check(stream->available() == 0, "tls handshake failure: nothing of the answer is kept");
            test.finish();
        });
        test.run();
    }

    // S4: every operation of a stream that is not connected is answered once with not_connected, and never waits
    void test_not_connected_posts() {
        fixture test("not connected");
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", 1, tls_mode::plain);
        const auto left = std::make_shared<int>(4);
        const auto done = [&, left] {
            if (--*left == 0) test.finish();
        };
        stream->async_write(std::make_shared<const std::string>("PING"), [&, done](const error_code& ec, std::size_t) {
            check(ec == asio::error::not_connected, "not connected: write");
            done();
        });
        stream->async_read_until("\r\n", [&, done](const error_code& ec, std::size_t) {
            check(ec == asio::error::not_connected, "not connected: read_until");
            done();
        });
        stream->async_read_exactly(1, [&, done](const error_code& ec, std::size_t) {
            check(ec == asio::error::not_connected, "not connected: read_exactly");
            done();
        });
        stream->async_read_some(4, [&, done](const error_code& ec, std::string_view) {
            check(ec == asio::error::not_connected, "not connected: read_some");
            done();
        });
        test.run();
    }

    // S4: a second async_connect() with a new host and port works, and remote_endpoint() follows it. "localhost" has
    // both families while the server listens on one of them, so the race has to fall back to the other one
    void test_reconnect() {
        fixture test("reconnect");
        loopback first(test.io());
        loopback second(test.io());
        first.serve([](tcp::socket socket) { send_and_close(accept_one(std::move(socket)), "1"); });
        second.serve([](tcp::socket socket) { send_and_close(accept_one(std::move(socket)), "2"); });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", first.port(), tls_mode::plain);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint& where) {
            check(!ec, "reconnect: the first connect");
            if (ec) return test.finish();
            check(where.port() == first.port(), "reconnect: the answer carries the endpoint");
            check(stream->remote_endpoint() && stream->remote_endpoint()->port() == first.port(),
                "reconnect: remote_endpoint() is the first server");
            stream->async_connect("localhost", second.port(), [&](const error_code& second_ec, const tcp::endpoint& now) {
                check(!second_ec, "reconnect: the second connect finds the address that answers");
                check(now.port() == second.port(), "reconnect: the second endpoint is reported");
                check(stream->connected(), "reconnect: the stream is connected again");
                check(stream->remote_endpoint() && stream->remote_endpoint()->port() == second.port(),
                    "reconnect: remote_endpoint() follows the second connect");
                stream->async_read_exactly(1, [&](const error_code& read_ec, std::size_t) {
                    check(!read_ec, "reconnect: the second server is read");
                    check(stream->take(1) == "2", "reconnect: the answer comes from the second server");
                    test.finish();
                });
            });
        });
        test.run();
    }

    // S8: a socket that somebody else has made (a proxy, for instance) is given to the stream as it is
    void test_adopt() {
        fixture test("adopt");
        loopback server(test.io());
        server.serve([](tcp::socket socket) { send_and_close(accept_one(std::move(socket)), "HELLO"); });

        auto stream = tcp_stream::create(test.io(), "127.0.0.1", 0, tls_mode::plain);
        const auto socket = std::make_shared<tcp::socket>(stream->get_executor());
        socket->async_connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), server.port()),
            [&, socket](const error_code& ec) {
                check(!ec, "adopt: the socket of somebody else is connected");
                if (ec) return test.finish();
                const auto where = socket->remote_endpoint();
                stream->async_adopt(std::move(*socket), where, [&](const error_code& adopt_ec, const tcp::endpoint& now) {
                    check(!adopt_ec, "adopt: the stream takes the socket");
                    check(stream->connected(), "adopt: the stream is connected");
                    check(now.port() == server.port(), "adopt: the endpoint is reported");
                    check(stream->remote_endpoint() && stream->remote_endpoint()->port() == server.port(),
                        "adopt: remote_endpoint() is the adopted one");
                    stream->async_read_exactly(5, [&](const error_code& read_ec, std::size_t) {
                        check(!read_ec, "adopt: the data is read through the stream");
                        check(stream->take(5) == "HELLO", "adopt: the data is what the server has sent");
                        test.finish();
                    });
                });
            });
        test.run();
    }

    // S6: the type of the executor is not a part of the stream: a thread pool is an executor just as an io_context
    // is, and the callbacks come on the strand of the stream all the same
    void test_other_executor() {
        fixture test("other executor");
        loopback server(test.io());
        server.serve([](tcp::socket socket) { send_and_close(accept_one(std::move(socket)), "OK"); });

        const auto main_thread = std::this_thread::get_id();
        asio::thread_pool pool(2);
        bool connected_ok = false, callback_on_pool = false, data_ok = false;
        {
            const auto stream = tcp_stream::create(pool.get_executor(), "127.0.0.1", server.port(), tls_mode::plain);
            stream->async_connect([&, stream](const error_code& ec, const tcp::endpoint& endpoint) {
                connected_ok = !ec && endpoint.port() == server.port();
                callback_on_pool = std::this_thread::get_id() != main_thread;
                if (ec) return asio::post(test.io(), [&] { test.finish(); });
                stream->async_read_exactly(2, [&, stream](const error_code& read_ec, std::size_t) {
                    data_ok = !read_ec && stream->take(2) == "OK";
                    asio::post(test.io(), [&] { test.finish(); });
                });
            });
            test.run();
            pool.join();
        }
        check(connected_ok, "other executor: the stream connects on a thread pool");
        check(callback_on_pool, "other executor: the callbacks run on the pool, not on the caller");
        check(data_ok, "other executor: the data of the server is read through the stream");
    }

    // S5: the certificate of the server is signed by a CA that the client trusts and it is for the name of the server:
    // the connection is up and the information about the certificate is there
    void test_tls_verified() {
        fixture test("tls verified");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        tls_server server(test.io(), make_certificate(&ca, "localhost", 2));
        server.accept();

        tls_options options;
        options.ca_file = ca_file.path();
        options.expected_host = "localhost";    // connected is the address 127.0.0.1, the certificate is for the name
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "tls verified: " + ec.message());
            check(stream->connected() && stream->tls_active(), "tls verified: the stream is connected with TLS");
            check(stream->tls_version().starts_with("TLSv1."), "tls verified: the version of TLS is known");
            check(!stream->cipher().empty(), "tls verified: the cipher is known");
            const auto certificate = stream->peer_certificate();
            check(certificate && certificate->subject.find("CN=localhost") != std::string::npos,
                "tls verified: the subject");
            check(certificate && certificate->issuer.find("ashprenger test CA") != std::string::npos,
                "tls verified: the issuer");
            check(certificate && certificate->sha256.size() == 64, "tls verified: the fingerprint");
            check(certificate && !certificate->revoked, "tls verified: nothing has found it revoked");
            check(!stream->last_tls_failure(), "tls verified: nothing has failed");
            check(stream->channel_binding_server_end_point().size() == 32,
                "tls verified: the channel binding of the certificate");
            test.finish();
        });
        test.run();
    }

    // S5: a certificate that is good but is for another server is refused: the address 127.0.0.1 is not that name
    void test_tls_name_mismatch() {
        fixture test("tls name mismatch");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        tls_server server(test.io(), make_certificate(&ca, "imap.example.com", 3));
        server.accept();

        tls_options options;
        options.ca_file = ca_file.path();
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(ec == make_error_code(tls_errc::certificate_name_mismatch), "tls name mismatch: " + ec.message());
            check(!stream->connected() && !stream->tls_active(), "tls name mismatch: nothing is connected");
            check(!stream->peer_certificate(), "tls name mismatch: there is no certificate to trust");
            const auto failure = stream->last_tls_failure();
            check(failure && !failure->reason.empty(), "tls name mismatch: the reason is kept");
            check(failure && failure->certificate.subject.find("CN=imap.example.com") != std::string::npos,
                "tls name mismatch: the certificate that has failed is kept");
            test.finish();
        });
        test.run();
    }


    // S5: a certificate that is signed by itself is refused, and the reason names it as such
    void test_tls_self_signed() {
        fixture test("tls self signed");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());     // the CA of the test, which has not signed this certificate
        tls_server server(test.io(), make_certificate(nullptr, "localhost", 4));
        server.accept();

        tls_options options;
        options.ca_file = ca_file.path();
        options.expected_host = "localhost";
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(ec == make_error_code(tls_errc::certificate_self_signed), "tls self signed: " + ec.message());
            check(!stream->connected(), "tls self signed: nothing is connected");
            const auto failure = stream->last_tls_failure();
            check(failure && failure->certificate.sha256.size() == 64,
                "tls self signed: the fingerprint of the certificate is kept");
            test.finish();
        });
        test.run();
    }

    // S5: on_untrusted decides about a certificate that is not trusted, and the fingerprint it shows is the key of the
    // next connection: trusted_sha256 accepts the certificate and nobody is asked again
    void test_tls_untrusted() {
        fixture test("tls untrusted");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        tls_server server(test.io(), make_certificate(nullptr, "localhost", 5));   // signed by itself
        server.accept();
        server.accept();

        const auto asked = std::make_shared<int>(0);
        const auto fingerprint = std::make_shared<std::string>();
        tls_options options;
        options.ca_file = ca_file.path();
        options.expected_host = "localhost";
        options.on_untrusted = [asked, fingerprint](const certificate_info& certificate, const error_code& reason) {
            ++*asked;
            *fingerprint = certificate.sha256;
            return reason.value() != 0;     // the reason that has to be shown to a person
        };
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&, asked, fingerprint](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "tls untrusted: the answer of on_untrusted is the answer of the connection: " + ec.message());
            check(*asked == 1, "tls untrusted: on_untrusted is asked once");
            check(fingerprint->size() == 64, "tls untrusted: the fingerprint of the certificate is offered");
            check(stream->peer_certificate().has_value(), "tls untrusted: the certificate is kept");

            tls_options trusted;
            trusted.ca_file = ca_file.path();
            trusted.expected_host = "localhost";
            trusted.trusted_sha256 = {*fingerprint};
            trusted.on_untrusted = [asked](const certificate_info&, const error_code&) {
                ++*asked;
                return false;
            };
            auto second = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, trusted);
            second->async_connect([&, second, asked](const error_code& connect_ec, const tcp::endpoint&) {
                check(!connect_ec, "tls untrusted: trusted_sha256 accepts the certificate: " + connect_ec.message());
                check(*asked == 1, "tls untrusted: nobody is asked about a certificate that is trusted");
                test.finish();
            });
        });
        test.run();
    }


    // S5 and S7: a pinned key that is not the key of the server is refused even without the check of the certificate;
    // the list of the revoked certificates ends the connection of a certificate that is in it; a check of the revocation
    // that cannot be done is no check that has passed
    void test_tls_pin_and_revocation() {
        fixture test("tls pin and revocation");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        tls_server server(test.io(), make_certificate(&ca, "localhost", 6));
        server.accept();
        server.accept();

        tls_options pinned;
        pinned.verify = false;      // the pin is the only check that is wanted
        pinned.pinned_spki_sha256 = {"00"};
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, pinned);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(ec == make_error_code(tls_errc::certificate_pin_mismatch), "tls pin: " + ec.message());
            check(!stream->connected(), "tls pin: nothing is connected");
            const auto pin_failure = stream->last_tls_failure();
            check(pin_failure && !pin_failure->certificate.spki_sha256.empty(),
                "tls pin: the key that has been offered is kept");

            // The file must live until the handler of the connection below: the handler runs after this one returns
            const auto crl_file = std::make_shared<temporary_file>(make_crl(ca, 6));    // the serial of the certificate
            tls_options revocation;
            revocation.ca_file = ca_file.path();
            revocation.crl_file = crl_file->path();
            revocation.check_revocation = true;
            revocation.expected_host = "localhost";
            auto checked = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, revocation);
            checked->async_connect([&, checked, crl_file](const error_code& revoked_ec, const tcp::endpoint&) {
                check(revoked_ec == make_error_code(tls_errc::certificate_invalid),
                    "tls revocation: " + revoked_ec.message());
                const auto failure = checked->last_tls_failure();
                check(failure && failure->certificate.revoked, "tls revocation: the certificate is reported as revoked");
                check(!checked->connected(), "tls revocation: a revoked certificate is no connection");

                tls_options impossible;
                impossible.check_revocation = true;     // and no crl_file
                auto refused = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, impossible);
                refused->async_connect([&, refused, crl_file](const error_code& refused_ec, const tcp::endpoint&) {
                    check(refused_ec == asio::error::invalid_argument,
                        "tls revocation: a check without a list of the revoked certificates is invalid_argument");
                    check(!refused->connected(), "tls revocation: nothing is connected");

                    tls_options no_verify;
                    no_verify.verify = false;
                    no_verify.check_revocation = true;
                    no_verify.crl_file = crl_file->path();
                    auto refused_no_verify = tcp_stream::create(test.io(), "127.0.0.1", server.port(),
                        tls_mode::implicit_tls, no_verify);
                    refused_no_verify->async_connect([&, refused_no_verify](const error_code& no_verify_ec, const tcp::endpoint&) {
                        check(no_verify_ec == asio::error::invalid_argument,
                            "tls revocation: check_revocation without verify is invalid_argument");
                        check(!refused_no_verify->connected(), "tls revocation: verify=false connects nothing");
                        test.finish();
                    });
                });
            });
        });
        test.run();
    }
    // S8: HTTP CONNECT through a local proxy; the bytes after the response are the beginning of the tunnel and
    // must not be lost
    void test_proxy_http_connect() {
        fixture test("proxy http connect");
        loopback proxy_server(test.io());
        std::string seen;
        proxy_server.serve([&](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto buffer = std::make_shared<asio::streambuf>();
            asio::async_read_until(*peer, *buffer, "\r\n\r\n", [&, peer, buffer](const error_code& ec, std::size_t bytes) {
                if (ec) {
                    check(false, "proxy http: the server reads the request");
                    return;
                }
                const auto data = buffer->data();
                seen.assign(asio::buffers_begin(data), asio::buffers_begin(data) + static_cast<std::ptrdiff_t>(bytes));
                send(peer, "HTTP/1.1 200 Connection established\r\n\r\nTUNNEL");
            });
        });

        auto stream = tcp_stream::create(test.io(), "mail.example.com", 993, tls_mode::plain);
        proxy_options proxy;
        proxy.kind = proxy_kind::http_connect;
        proxy.host = "127.0.0.1";
        proxy.port = proxy_server.port();
        proxy.username = "u";
        proxy.password = "p";
        async_connect_proxy(stream, "mail.example.com", 993, proxy, [&](const error_code& ec, const tcp::endpoint& where) {
            check(!ec, "proxy http: connect: " + ec.message());
            check(seen.find("CONNECT mail.example.com:993 HTTP/1.1\r\n") != std::string::npos, "proxy http: the request line");
            check(seen.find("Proxy-Authorization: Basic dTpw\r\n") != std::string::npos, "proxy http: Basic authorization");
            check(stream->connected() && where.port() == proxy_server.port(), "proxy http: the adopted socket is connected");
            if (ec) return test.finish();
            stream->async_read_exactly(6, [&](const error_code& read_ec, std::size_t) {
                check(!read_ec && stream->take(6) == "TUNNEL", "proxy http: the tunnel starts at its first byte");
                test.finish();
            });
        });
        test.run();
    }

    // S8: SOCKS5 with user name and password, then the tunnel bytes
    void test_proxy_socks5() {
        fixture test("proxy socks5");
        loopback proxy_server(test.io());
        std::string seen_host;
        uint16_t seen_port = 0;
        proxy_server.serve([&](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto greeting = std::make_shared<std::array<char, 3>>();
            asio::async_read(*peer, asio::buffer(*greeting), [&, peer, greeting](const error_code& ec, std::size_t) {
                if (ec) return;
                check(greeting->at(0) == 5 && greeting->at(1) == 1 && greeting->at(2) == 2, "proxy socks5: the greeting");
                send(peer, std::string("\x05\x02", 2));
                auto auth = std::make_shared<std::array<char, 5>>();
                asio::async_read(*peer, asio::buffer(*auth), [&, peer, auth](const error_code& ec2, std::size_t) {
                    if (ec2) return;
                    check(auth->at(0) == 1 && auth->at(1) == 1 && auth->at(2) == 'u' && auth->at(3) == 1 && auth->at(4) == 'p',
                        "proxy socks5: the user name and the password");
                    send(peer, std::string("\x01\x00", 2));
                    auto header = std::make_shared<std::array<char, 5>>();
                    asio::async_read(*peer, asio::buffer(*header), [&, peer, header](const error_code& ec3, std::size_t) {
                        if (ec3) return;
                        const auto length = static_cast<std::size_t>(static_cast<unsigned char>(header->at(4)));
                        auto rest = std::make_shared<std::string>(length + 2, '\0');
                        asio::async_read(*peer, asio::buffer(rest->data(), rest->size()),
                            [&, peer, header, rest, length](const error_code& ec4, std::size_t) {
                                if (ec4) return;
                                check(header->at(0) == 5 && header->at(1) == 1 && header->at(2) == 0 && header->at(3) == 3,
                                    "proxy socks5: the CONNECT request");
                                seen_host = rest->substr(0, length);
                                seen_port = static_cast<uint16_t>(static_cast<unsigned char>((*rest)[length]) << 8 |
                                    static_cast<unsigned char>((*rest)[length + 1]));
                                send(peer, std::string("\x05\x00\x00\x03\x04" "abcd" "\x12\x34", 11) + "SOCKS!");
                            });
                    });
                });
            });
        });

        auto stream = tcp_stream::create(test.io(), "mail.example.com", 993, tls_mode::plain);
        proxy_options proxy;
        proxy.kind = proxy_kind::socks5;
        proxy.host = "127.0.0.1";
        proxy.port = proxy_server.port();
        proxy.username = "u";
        proxy.password = "p";
        async_connect_proxy(stream, "mail.example.com", 993, proxy, [&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "proxy socks5: connect: " + ec.message());
            check(seen_host == "mail.example.com" && seen_port == 993, "proxy socks5: the target host and port");
            if (ec) return test.finish();
            stream->async_read_exactly(6, [&](const error_code& read_ec, std::size_t) {
                check(!read_ec && stream->take(6) == "SOCKS!", "proxy socks5: the tunnel bytes");
                test.finish();
            });
        });
        test.run();
    }

    // S7: the CRL is taken from the CRL Distribution Points of the certificate (a file:// URI here)
    void test_tls_cdp_revoked() {
        fixture test("tls cdp revoked");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        const auto crl = std::make_shared<temporary_file>(make_crl(ca, 7));
        tls_server server(test.io(), make_certificate(&ca, "localhost", 7, "file://" + crl->path()));
        server.accept();
        tls_options options;
        options.ca_file = ca_file.path();
        options.check_crl_distribution_points = true;
        options.allow_local_urls = true;
        options.expected_host = "localhost";
        options.revocation_timeout = std::chrono::seconds(5);
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&, stream, crl](const error_code& ec, const tcp::endpoint&) {
            check(ec == make_error_code(tls_errc::certificate_invalid), "tls cdp revoked: " + ec.message());
            const auto failure = stream->last_tls_failure();
            check(failure && failure->certificate.revoked, "tls cdp revoked: the certificate is reported as revoked");
            test.finish();
        });
        test.run();
    }

    // S7: a CRL from the CRL Distribution Points names another serial: the connection is good
    void test_tls_cdp_allowed() {
        fixture test("tls cdp allowed");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        const auto crl = std::make_shared<temporary_file>(make_crl(ca, 7));
        tls_server server(test.io(), make_certificate(&ca, "localhost", 8, "file://" + crl->path()));
        server.accept();
        tls_options options;
        options.ca_file = ca_file.path();
        options.check_crl_distribution_points = true;
        options.allow_local_urls = true;
        options.expected_host = "localhost";
        options.revocation_timeout = std::chrono::seconds(5);
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&, stream, crl](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "tls cdp allowed: " + ec.message());
            check(stream->connected(), "tls cdp allowed: the stream is connected");
            test.finish();
        });
        test.run();
    }

    // S7: check_ocsp sends the request to the AIA responder (a local HTTP server here) and accepts the good answer
    void test_tls_ocsp_request() {
        fixture test("tls ocsp request");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        // The responder runs on its own io_context and thread: the check inside the handshake does its HTTP request
        // synchronously, so a responder on the io_context of the test would wait for the blocked thread
        asio::io_context responder_io;
        loopback responder(responder_io);
        std::mutex request_mutex;
        std::string request_text;
        const auto response = std::make_shared<std::string>();
        responder.serve([&, response](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto buffer = std::make_shared<asio::streambuf>();
            asio::async_read_until(*peer, *buffer, "\r\n\r\n", [&, peer, buffer, response](const error_code& ec, std::size_t bytes) {
                if (ec) {
                    check(false, "tls ocsp request: the responder reads the request");
                    return;
                }
                const auto data = buffer->data();
                {
                    std::lock_guard lock(request_mutex);
                    request_text.assign(asio::buffers_begin(data), asio::buffers_begin(data) + static_cast<std::ptrdiff_t>(bytes));
                }
                send(peer, "HTTP/1.1 200 OK\r\nContent-Type: application/ocsp-response\r\nContent-Length: "
                    + std::to_string(response->size()) + "\r\nConnection: close\r\n\r\n" + *response);
            });
        });
        const auto identity = make_certificate(&ca, "localhost", 10, {},
            "http://127.0.0.1:" + std::to_string(responder.port()) + "/ocsp");
        *response = make_ocsp_response(ca, identity);
        check(!response->empty(), "tls ocsp request: the response is made");
        std::thread responder_thread([&] { responder_io.run(); });

        tls_server server(test.io(), identity);
        server.accept();
        tls_options options;
        options.ca_file = ca_file.path();
        options.check_ocsp = true;
        options.expected_host = "localhost";
        options.revocation_timeout = std::chrono::seconds(5);
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&, stream, response](const error_code& ec, const tcp::endpoint&) {
            const auto failure = stream->last_tls_failure();
            check(!ec, "tls ocsp request: " + ec.message() + (failure ? " (" + failure->reason + ")" : ""));
            {
                std::lock_guard lock(request_mutex);
                check(request_text.find("POST /ocsp HTTP/1.1") != std::string::npos, "tls ocsp request: POST to the AIA URI");
            }
            check(stream->connected(), "tls ocsp request: the stream is connected");
            test.finish();
        });
        test.run();
        responder_io.stop();
        responder_thread.join();
    }

    // S7: a stapled OCSP response is used without any request to a responder (there is no AIA URI here)
    void test_tls_ocsp_stapled() {
        fixture test("tls ocsp stapled");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        const auto identity = make_certificate(&ca, "localhost", 11);
        tls_server server(test.io(), identity, make_ocsp_response(ca, identity));
        server.accept();
        tls_options options;
        options.ca_file = ca_file.path();
        options.check_ocsp = true;
        options.expected_host = "localhost";
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&, stream](const error_code& ec, const tcp::endpoint&) {
            const auto failure = stream->last_tls_failure();
            check(!ec, "tls ocsp stapled: " + ec.message() + (failure ? " (" + failure->reason + ")" : ""));
            check(stream->connected(), "tls ocsp stapled: the stream is connected");
            test.finish();
        });
        test.run();
    }

    // S7: a stapled OCSP response whose CertID uses SHA-256
    void test_tls_ocsp_stapled_sha256() {
        fixture test("tls ocsp stapled sha256");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        const auto identity = make_certificate(&ca, "localhost", 13);
        tls_server server(test.io(), identity, make_ocsp_response(ca, identity, EVP_sha256()));
        server.accept();
        tls_options options;
        options.ca_file = ca_file.path();
        options.check_ocsp = true;
        options.expected_host = "localhost";
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&, stream](const error_code& ec, const tcp::endpoint&) {
            const auto failure = stream->last_tls_failure();
            check(!ec, "tls ocsp stapled sha256: " + ec.message() + (failure ? " (" + failure->reason + ")" : ""));
            check(stream->connected(), "tls ocsp stapled sha256: the stream is connected");
            test.finish();
        });
        test.run();
    }

    void test_decode_chunked() {
        using tls_detail::decode_chunked;
        check(decode_chunked("5\r\nhello\r\n0\r\n\r\n") == "hello", "decode_chunked: a whole body");
        check(decode_chunked("10\r\nabc") == "abc", "decode_chunked: a truncated chunk does not throw");
        check(decode_chunked("3\r\nabcXX") == "abc", "decode_chunked: a broken terminator does not throw");
        using tls_detail::parse_http_url;
        check(parse_http_url("http://example.com/a\r\nX-Injected: 1").host.empty(),
            "http url: CRLF in the path is refused");
        check(parse_http_url("http://exa mple.com/").host.empty(), "http url: a space in the host is refused");
        check(parse_http_url("http://example.com:0/").host.empty(), "http url: a zero port is refused");
        check(parse_http_url("http://example.com:80/ok").host == "example.com", "http url: a normal url");
    }

    // S7: a peer certificate cannot make the client read a local file by default
    void test_tls_cdp_local_file_refused() {
        fixture test("tls cdp local file refused");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        const auto crl = std::make_shared<temporary_file>(make_crl(ca, 12));
        tls_server server(test.io(), make_certificate(&ca, "localhost", 12, "file://" + crl->path()));
        server.accept();
        tls_options options;
        options.ca_file = ca_file.path();
        options.check_crl_distribution_points = true;
        options.expected_host = "localhost";
        options.revocation_timeout = std::chrono::seconds(5);
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&, stream, crl](const error_code& ec, const tcp::endpoint&) {
            check(ec == make_error_code(tls_errc::certificate_invalid),
                "tls cdp local file: a file:// CDP is refused by default: " + ec.message());
            check(!stream->connected(), "tls cdp local file: nothing is connected");
            const auto failure = stream->last_tls_failure();
            check(failure && !failure->certificate.revoked,
                "tls cdp local file: a missing CRL is not a revoked certificate");
            test.finish();
        });
        test.run();
    }

    // S8: the validation errors reach the callback asynchronously, on the strand of the stream
    void test_proxy_validation() {
        fixture test("proxy validation");
        bool armed = false;
        auto stream = tcp_stream::create(test.io(), "mail.example.com", 993, tls_mode::plain);
        proxy_options proxy;
        proxy.kind = proxy_kind::http_connect;
        proxy.port = 1080;
        async_connect_proxy(stream, "mail.example.com", 993, proxy, [&](const error_code& ec, const tcp::endpoint&) {
            check(armed, "proxy validation: the callback is asynchronous");
            check(ec == asio::error::invalid_argument,
                "proxy validation: an empty proxy host is invalid_argument: " + ec.message());
            test.finish();
        });
        armed = true;
        test.run();
    }

    void test_proxy_http_ipv6() {
        fixture test("proxy http ipv6");
        loopback proxy_server(test.io());
        std::string seen;
        proxy_server.serve([&](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto buffer = std::make_shared<asio::streambuf>();
            asio::async_read_until(*peer, *buffer, "\r\n\r\n", [&, peer, buffer](const error_code& ec, std::size_t) {
                if (ec) return;
                const auto data = buffer->data();
                seen.assign(asio::buffers_begin(data), asio::buffers_begin(data) + static_cast<std::ptrdiff_t>(buffer->size()));
                send(peer, "HTTP/1.1 403 Forbidden\r\n\r\n");
            });
        });
        auto stream = tcp_stream::create(test.io(), "2001:db8::1", 443, tls_mode::plain);
        proxy_options proxy;
        proxy.kind = proxy_kind::http_connect;
        proxy.host = "127.0.0.1";
        proxy.port = proxy_server.port();
        async_connect_proxy(stream, "2001:db8::1", 443, proxy, [&](const error_code& ec, const tcp::endpoint&) {
            check(ec == boost::system::errc::make_error_code(boost::system::errc::permission_denied),
                "proxy http ipv6: 403 is permission_denied: " + ec.message());
            check(seen.find("CONNECT [2001:db8::1]:443 HTTP/1.1\r\n") != std::string::npos,
                "proxy http ipv6: bracketed authority");
            check(seen.find("\r\nHost: [2001:db8::1]:443\r\n") != std::string::npos,
                "proxy http ipv6: bracketed Host header");
            test.finish();
        });
        test.run();
    }

    void test_proxy_socks5_ipv4() {
        fixture test("proxy socks5 ipv4");
        loopback proxy_server(test.io());
        std::array<unsigned char, 4> seen_address{};
        uint16_t seen_port = 0;
        bool address_type_ok = false;
        proxy_server.serve([&](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto greeting = std::make_shared<std::array<char, 3>>();
            asio::async_read(*peer, asio::buffer(*greeting), [&, peer, greeting](const error_code& ec, std::size_t) {
                if (ec) return;
                check(greeting->at(0) == 5 && greeting->at(1) == 1 && greeting->at(2) == 0,
                    "proxy socks5 ipv4: the greeting");
                send(peer, std::string("\x05\x00", 2));
                auto header = std::make_shared<std::array<char, 4>>();
                asio::async_read(*peer, asio::buffer(*header), [&, peer, header](const error_code& ec2, std::size_t) {
                    if (ec2) return;
                    check(header->at(0) == 5 && header->at(1) == 1 && header->at(2) == 0,
                        "proxy socks5 ipv4: the request header");
                    address_type_ok = static_cast<unsigned char>(header->at(3)) == 0x01;
                    auto rest = std::make_shared<std::array<char, 6>>();
                    asio::async_read(*peer, asio::buffer(*rest), [&, peer, rest](const error_code& ec3, std::size_t) {
                        if (ec3) return;
                        for (int i = 0; i < 4; ++i)
                            seen_address[static_cast<std::size_t>(i)] = static_cast<unsigned char>((*rest)[i]);
                        seen_port = static_cast<uint16_t>(static_cast<unsigned char>((*rest)[4]) << 8 |
                            static_cast<unsigned char>((*rest)[5]));
                        send(peer, std::string("\x05\x01\x00\x01\x00\x00\x00\x00\x00\x00", 10));
                    });
                });
            });
        });
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", 993, tls_mode::plain);
        proxy_options proxy;
        proxy.kind = proxy_kind::socks5;
        proxy.host = "127.0.0.1";
        proxy.port = proxy_server.port();
        async_connect_proxy(stream, "127.0.0.1", 993, proxy, [&](const error_code& ec, const tcp::endpoint&) {
            check(ec == boost::system::errc::make_error_code(boost::system::errc::connection_refused),
                "proxy socks5 ipv4: the proxy refuses: " + ec.message());
            check(address_type_ok && seen_address == std::array<unsigned char, 4> {127, 0, 0, 1} && seen_port == 993,
                "proxy socks5 ipv4: ATYP 0x01 and the address bytes");
            test.finish();
        });
        test.run();
    }

    void test_proxy_none_target() {
        fixture test("proxy none target");
        loopback server(test.io());
        server.serve([](tcp::socket socket) { send(accept_one(std::move(socket)), "OK"); });
        auto stream = tcp_stream::create(test.io(), "old.example", 25, tls_mode::plain);
        proxy_options proxy;
        proxy.kind = proxy_kind::none;
        async_connect_proxy(stream, "127.0.0.1", server.port(), proxy, [&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "proxy none: connect to the given target: " + ec.message());
            if (ec) return test.finish();
            stream->async_read_exactly(2, [&](const error_code& read_ec, std::size_t) {
                check(!read_ec && stream->take(2) == "OK", "proxy none: the given target answers");
                test.finish();
            });
        });
        test.run();
    }

    void test_proxy_http_injection() {
        fixture test("proxy http injection");
        auto stream = tcp_stream::create(test.io(), "host:443\r\nX-Injected: 1", 443, tls_mode::plain);
        proxy_options proxy;
        proxy.kind = proxy_kind::http_connect;
        proxy.host = "127.0.0.1";
        proxy.port = 1080;
        async_connect_proxy(stream, "host:443\r\nX-Injected: 1", 443, proxy,
            [&](const error_code& ec, const tcp::endpoint&) {
                check(ec == asio::error::invalid_argument,
                    "proxy http: CRLF in the target host is refused: " + ec.message());
                test.finish();
            });
        test.run();
    }

    void test_proxy_null_stream() {
        std::atomic<bool> called {false};
        async_connect_proxy(nullptr, "mail.example.com", 993, proxy_options {},
            [&](const error_code& ec, const tcp::endpoint&) {
                check(ec == asio::error::invalid_argument, "proxy null stream: invalid_argument");
                called = true;
            });
        for (int i = 0; i < 200 && !called; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        check(called, "proxy null stream: the callback is called");
    }

    // S8: long SOCKS5 credentials are refused instead of truncating the length byte
    void test_proxy_socks5_credentials() {
        fixture test("proxy socks5 credentials");
        loopback proxy_server(test.io());
        socket_ptr peer;
        proxy_server.serve([&peer](tcp::socket socket) { peer = accept_one(std::move(socket)); });

        auto stream = tcp_stream::create(test.io(), "mail.example.com", 993, tls_mode::plain);
        proxy_options proxy;
        proxy.kind = proxy_kind::socks5;
        proxy.host = "127.0.0.1";
        proxy.port = proxy_server.port();
        proxy.username = std::string(256, 'u');
        proxy.password = "p";
        async_connect_proxy(stream, "mail.example.com", 993, proxy, [&](const error_code& ec, const tcp::endpoint&) {
            check(ec == boost::system::errc::make_error_code(boost::system::errc::invalid_argument),
                "proxy socks5 credentials: a long user name is invalid_argument: " + ec.message());
            test.finish();
        });
        test.run();
    }

    // S1: a second read is already_started also when the second one would be satisfied by the buffer at once
    void test_read_exactly_does_not_overlap() {
        fixture test("read_exactly does not overlap");
        loopback server(test.io());
        socket_ptr peer;
        server.serve([&peer](tcp::socket socket) {
            peer = accept_one(std::move(socket));
            send(peer, "X");
        });
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "overlap: connect");
            if (ec) return test.finish();
            // First get one byte into the buffer deterministically
            stream->async_read_exactly(1, [&](const error_code& first_ec, const std::size_t first_size) {
                check(!first_ec && first_size == 1 && stream->available() == 1, "overlap: the byte is buffered");
                // Now a read waits for more data while the buffer already satisfies another read_exactly(1)
                stream->async_read_until("\n", [](const error_code&, std::size_t) {});
                stream->async_read_exactly(1, [&](const error_code& read_ec, std::size_t) {
                    check(read_ec == asio::error::already_started,
                        "overlap: read_exactly during read_until is already_started");
                    test.finish();
                });
            });
        });
        test.run();
    }

    // S1: two reads that would finish from the buffer at once still do not overlap: the second gets already_started
    void test_immediate_read_does_not_overlap() {
        fixture test("immediate read does not overlap");
        loopback server(test.io());
        socket_ptr peer;
        server.serve([&peer](tcp::socket socket) {
            peer = accept_one(std::move(socket));
            send(peer, "X\n");
        });
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        int calls = 0;
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "immediate read: connect");
            if (ec) return test.finish();
            stream->async_read_until("\n", [&](const error_code& read_ec, const std::size_t size) {
                check(!read_ec && size == 2, "immediate read: the line is in the buffer");
                stream->async_read_exactly(1, [&](const error_code& first_ec, const std::size_t first_size) {
                    check(!first_ec && first_size == 1, "immediate read: the first read succeeds");
                    if (++calls == 2) test.finish();
                });
                stream->async_read_exactly(1, [&](const error_code& second_ec, std::size_t) {
                    check(second_ec == asio::error::already_started,
                        "immediate read: the second read is already_started");
                    if (++calls == 2) test.finish();
                });
            });
        });
        test.run();
    }

    // two empty writes do not both succeed while the first one is still being reported
    void test_empty_write_does_not_overlap() {
        fixture test("empty write does not overlap");
        loopback server(test.io());
        socket_ptr peer;
        server.serve([&peer](tcp::socket socket) { peer = accept_one(std::move(socket)); });
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        int calls = 0;
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "empty write: connect");
            if (ec) return test.finish();
            stream->async_write(std::make_shared<const std::string>(), [&](const error_code& first_ec, const std::size_t first_size) {
                check(!first_ec && first_size == 0, "empty write: the first write succeeds");
                if (++calls == 2) test.finish();
            });
            stream->async_write(std::make_shared<const std::string>(), [&](const error_code& second_ec, std::size_t) {
                check(second_ec == asio::error::already_started, "empty write: the second write is already_started");
                if (++calls == 2) test.finish();
            });
        });
        test.run();
    }

    // S1: async_read_some also refuses a size bigger than set_max_buffer_size() without allocating or closing,
    // and the default size (0) is reduced to the limit when the limit is smaller than 64 KiB
    void test_read_some_too_large() {
        fixture test("read_some too large");
        loopback server(test.io());
        socket_ptr peer;
        server.serve([&peer](tcp::socket socket) {
            peer = accept_one(std::move(socket));
            send(peer, "abcd");
        });
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->set_max_buffer_size(8);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "read_some too large: connect");
            if (ec) return test.finish();
            stream->async_read_some(9, [&](const error_code& read_ec, const std::string_view) {
                check(read_ec == asio::error::message_size, "read_some too large: message_size");
                check(stream->connected() && stream->available() == 0,
                    "read_some too large: the connection is not touched and nothing is buffered");
                stream->async_read_some(0, [&](const error_code& default_ec, const std::string_view data) {
                    check(!default_ec && !data.empty() && data.size() <= 8,
                        "read_some too large: the default size is clamped to the limit");
                    test.finish();
                });
            });
        });
        test.run();
    }

    // S8: a large HTTP CONNECT response split into several packets, with the tunnel bytes right after the header
    void test_proxy_http_header_split() {
        fixture test("proxy http header split");
        loopback proxy_server(test.io());
        proxy_server.serve([&](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto request = std::make_shared<asio::streambuf>();
            asio::async_read_until(*peer, *request, "\r\n\r\n", [peer, request](const error_code& ec, std::size_t) {
                if (ec) return;
                const auto first = std::make_shared<const std::string>(
                    "HTTP/1.1 200 Connection established\r\nX-Pad: " + std::string(5000, 'a') + "\r\n");
                // The second write starts only after the first has finished: no overlapping async_write
                asio::async_write(*peer, asio::buffer(*first), [peer, first](const error_code& write_ec, std::size_t) {
                    if (write_ec) return;
                    const auto timer = std::make_shared<asio::steady_timer>(peer->get_executor(), std::chrono::milliseconds(5));
                    timer->async_wait([peer, timer](const error_code& wait_ec) {
                        if (!wait_ec) send(peer, "\r\nTUNNEL");
                    });
                });
            });
        });
        auto stream = tcp_stream::create(test.io(), "mail.example.com", 993, tls_mode::plain);
        proxy_options proxy;
        proxy.kind = proxy_kind::http_connect;
        proxy.host = "127.0.0.1";
        proxy.port = proxy_server.port();
        async_connect_proxy(stream, "mail.example.com", 993, proxy, [&](const error_code& ec, const tcp::endpoint&) {
            check(!ec, "proxy http header split: connect: " + ec.message());
            if (ec) return test.finish();
            stream->async_read_exactly(6, [&](const error_code& read_ec, std::size_t) {
                check(!read_ec && stream->take(6) == "TUNNEL", "proxy http header split: the tunnel bytes follow the header");
                test.finish();
            });
        });
        test.run();
    }

    // S8: the SOCKS5 proxy cannot pick a method that was not offered, and the reserved byte must be zero
    void test_proxy_socks5_protocol() {
        fixture test("proxy socks5 protocol");
        loopback method_proxy(test.io());
        method_proxy.serve([](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto greeting = std::make_shared<std::array<char, 3>>();
            asio::async_read(*peer, asio::buffer(*greeting), [peer, greeting](const error_code& ec, std::size_t) {
                if (!ec) send(peer, std::string("\x05\x00", 2));    // no-auth although the client offered auth
            });
        });
        loopback reserved_proxy(test.io());
        reserved_proxy.serve([](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto greeting = std::make_shared<std::array<char, 3>>();
            asio::async_read(*peer, asio::buffer(*greeting), [peer, greeting](const error_code& ec, std::size_t) {
                if (ec) return;
                send(peer, std::string("\x05\x00", 2));
                auto request = std::make_shared<std::array<char, 5>>();
                asio::async_read(*peer, asio::buffer(*request), [peer, request](const error_code& ec2, std::size_t) {
                    if (!ec2) send(peer, std::string("\x05\x00\x01\x03", 4));   // reserved byte 0x01
                });
            });
        });
        loopback auth_proxy(test.io());
        auth_proxy.serve([](tcp::socket socket) {
            auto peer = accept_one(std::move(socket));
            auto greeting = std::make_shared<std::array<char, 3>>();
            asio::async_read(*peer, asio::buffer(*greeting), [peer, greeting](const error_code& ec, std::size_t) {
                if (!ec) send(peer, std::string("\x05\x02", 2));    // auth required although no-auth was offered
            });
        });

        int calls = 0;
        const auto expect_protocol_error = [&](const error_code& ec, const std::string& name) {
            check(ec == boost::system::errc::make_error_code(boost::system::errc::protocol_error),
                name + ": protocol_error: " + ec.message());
            if (++calls == 3) test.finish();
        };

        auto first = tcp_stream::create(test.io(), "mail.example.com", 993, tls_mode::plain);
        proxy_options auth;
        auth.kind = proxy_kind::socks5;
        auth.host = "127.0.0.1";
        auth.port = method_proxy.port();
        auth.username = "u";
        auth.password = "p";
        async_connect_proxy(first, "mail.example.com", 993, auth, [&](const error_code& ec, const tcp::endpoint&) {
            expect_protocol_error(ec, "proxy socks5 method not offered");
        });

        auto second = tcp_stream::create(test.io(), "mail.example.com", 993, tls_mode::plain);
        proxy_options plain;
        plain.kind = proxy_kind::socks5;
        plain.host = "127.0.0.1";
        plain.port = reserved_proxy.port();
        async_connect_proxy(second, "mail.example.com", 993, plain, [&](const error_code& ec, const tcp::endpoint&) {
            expect_protocol_error(ec, "proxy socks5 reserved byte");
        });

        auto third = tcp_stream::create(test.io(), "mail.example.com", 993, tls_mode::plain);
        proxy_options no_auth;
        no_auth.kind = proxy_kind::socks5;
        no_auth.host = "127.0.0.1";
        no_auth.port = auth_proxy.port();
        async_connect_proxy(third, "mail.example.com", 993, no_auth, [&](const error_code& ec, const tcp::endpoint&) {
            expect_protocol_error(ec, "proxy socks5 auth method not offered");
        });
        test.run();
    }

    // callbacks are called on the strand and never from inside the call that has started the operation, also when the
    // operation fails at once
    void test_callbacks_are_asynchronous() {
        fixture test("callbacks are asynchronous");
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", 1, tls_mode::plain);
        int calls = 0;
        bool returned = false;
        bool synchronous = false;
        const auto done_one = [&](const error_code& ec, const std::string& name) {
            if (!returned) synchronous = true;
            check(static_cast<bool>(ec), name + ": an error is reported");
            if (++calls == 2) test.finish();
        };
        asio::post(stream->get_executor(), [&] {
            stream->async_write(std::shared_ptr<const std::string>{}, [&](const error_code& ec, std::size_t) {
                done_one(ec, "write without data");
            });
            tcp::socket socket(stream->get_executor());
            stream->async_adopt(std::move(socket), tcp::endpoint(), [&](const error_code& ec, const tcp::endpoint&) {
                done_one(ec, "adopt a closed socket");
            });
            returned = true;
        });
        test.run();
        check(!synchronous, "callbacks are not called from inside the initiating call");
    }

    // an empty callback is allowed everywhere: no std::bad_function_call reaches io_context::run()
    void test_empty_callbacks() {
        fixture test("empty callbacks");
        loopback server(test.io());
        socket_ptr peer;
        server.serve([&peer](tcp::socket socket) { peer = accept_one(std::move(socket)); });
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::plain);
        stream->async_upgrade_tls(tcp_stream::upgrade_cb_t {});
        stream->async_connect(tcp_stream::connect_cb_t {});
        later(test.io(), [&] { test.finish(); });
        test.run();
    }

    // a failure in the preparation of TLS leaves no connection: remote_endpoint() is empty
    void test_tls_prepare_failure_clears_remote() {
        fixture test("tls prepare failure");
        loopback server(test.io());
        socket_ptr peer;
        server.serve([&peer](tcp::socket socket) { peer = accept_one(std::move(socket)); });
        tls_options options;
        options.check_revocation = true;    // no crl_file: prepare_tls() fails with invalid_argument
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&](const error_code& ec, const tcp::endpoint&) {
            check(ec == asio::error::invalid_argument, "tls prepare failure: invalid_argument: " + ec.message());
            check(!stream->connected(), "tls prepare failure: not connected");
            check(!stream->remote_endpoint().has_value(), "tls prepare failure: remote_endpoint() is empty");
            test.finish();
        });
        test.run();
    }

    // S7: check_ocsp without a responder (no staple, no AIA URI) is a failed check, not a passed one
    void test_tls_ocsp_missing() {
        fixture test("tls ocsp missing");
        auto ca = make_ca();
        const temporary_file ca_file(ca.pem());
        tls_server server(test.io(), make_certificate(&ca, "localhost", 9));
        server.accept();
        tls_options options;
        options.ca_file = ca_file.path();
        options.check_ocsp = true;
        options.expected_host = "localhost";
        auto stream = tcp_stream::create(test.io(), "127.0.0.1", server.port(), tls_mode::implicit_tls, options);
        stream->async_connect([&, stream](const error_code& ec, const tcp::endpoint&) {
            check(ec == make_error_code(tls_errc::certificate_invalid), "tls ocsp missing: " + ec.message());
            const auto failure = stream->last_tls_failure();
            check(failure && failure->reason.find("OCSP") != std::string::npos && !failure->certificate.revoked,
                "tls ocsp missing: the reason names OCSP and it is not a revocation");
            test.finish();
        });
        test.run();
    }
}

int main() {
    test_max_line();
    test_max_line_with_delimiter();
    test_eof_in_the_middle();
    test_eof_before_delimiter();
    test_take_and_consume();
    test_two_reads();
    test_write_and_read();
    test_read_to_eof_limit();
    test_read_some();
    test_disconnect_during_connect();
    test_disconnect_when_not_connected();
    test_upgrade_with_data();
    test_upgrade_refusals();
    test_read_exactly_too_large();
    test_tls_handshake_failure();
    test_tls_verified();
    test_tls_name_mismatch();
    test_tls_self_signed();
    test_tls_untrusted();
    test_tls_pin_and_revocation();
    test_tls_cdp_revoked();
    test_tls_cdp_allowed();
    test_tls_cdp_local_file_refused();
    test_decode_chunked();
    test_proxy_socks5_credentials();
    test_proxy_validation();
    test_proxy_http_ipv6();
    test_proxy_socks5_ipv4();
    test_proxy_none_target();
    test_proxy_http_injection();
    test_proxy_null_stream();
    test_read_exactly_does_not_overlap();
    test_immediate_read_does_not_overlap();
    test_empty_write_does_not_overlap();
    test_read_some_too_large();
    test_proxy_http_header_split();
    test_proxy_socks5_protocol();
    test_callbacks_are_asynchronous();
    test_empty_callbacks();
    test_tls_prepare_failure_clears_remote();
    test_tls_ocsp_request();
    test_tls_ocsp_stapled();
    test_tls_ocsp_stapled_sha256();
    test_tls_ocsp_missing();
    test_proxy_http_connect();
    test_proxy_socks5();
    test_not_connected_posts();
    test_reconnect();
    test_adopt();
    test_other_executor();

    if (failures != 0) {
        std::cout << "TCP stream: " << failures << " of the local tests have failed" << std::endl;
        return 1;
    }
    std::cout << "TCP stream: all the local tests have passed" << std::endl;
    return 0;
}