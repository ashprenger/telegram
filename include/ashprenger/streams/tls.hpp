// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// TLS options, certificate errors and information, CRL/OCSP checks and the system trust store.
//
// TLS for tcp_stream: the settings, the errors of the check of the certificate, the information about a certificate
// and the store of the trusted root certificates of the operating system.

#ifndef ASHPRENGER_STREAM_TLS_HPP
#define ASHPRENGER_STREAM_TLS_HPP

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/ocsp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/tls1.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>

#if defined(__APPLE__)
    #include <TargetConditionals.h>
    #if TARGET_OS_OSX
        #include <Security/Security.h>
        #define ASHPRENGER_STREAM_MACOS_ROOTS 1
    #endif
#elif defined(_WIN32)
    #include <windows.h>
    #include <wincrypt.h>
    // wincrypt.h defines these names as macros, OpenSSL uses them as types
    #undef X509_NAME
    #undef X509_EXTENSIONS
    #undef X509_CERT_PAIR
    #undef PKCS7_ISSUER_AND_SERIAL
    #undef PKCS7_SIGNER_INFO
    #undef OCSP_REQUEST
    #undef OCSP_RESPONSE
    #if defined(_MSC_VER)
        #pragma comment(lib, "crypt32.lib")
    #endif
    #define ASHPRENGER_STREAM_WINDOWS_ROOTS 1
#endif

namespace ashprenger::streams {

    // How the stream is protected
    enum class tls_mode {
        plain,          // no encryption, never: the passwords can be read on the way
        implicit_tls,   // TLS from the first byte (IMAP 993, SMTP 465)
        starttls        // without TLS at first; async_upgrade_tls() switches it on (IMAP 143, SMTP 587)
    };

    enum class tls_version { tls1_2, tls1_3 };

    // What a certificate says about itself
    struct certificate_info {
        std::string subject;        // e.g. "CN=imap.gmail.com"
        std::string issuer;
        std::string not_before;     // e.g. "Oct 27 08:35:43 2026 GMT"
        std::string not_after;
        std::string sha256;         // the fingerprint of the whole certificate, lowercase hex without separators
        std::string spki_sha256;    // the fingerprint of its public key (SubjectPublicKeyInfo), for pinning
        // The check of the revocation (tls_options::check_revocation) has found it revoked. It is not a property of
        // the certificate itself: a certificate that has never been checked has false here.
        bool revoked {false};
    };

    // The reasons why a certificate is not accepted
    enum class tls_errc {
        certificate_untrusted = 1,  // the issuer is unknown or is not trusted
        certificate_expired,
        certificate_not_yet_valid,
        certificate_self_signed,
        certificate_name_mismatch,  // the certificate is for another server
        certificate_invalid,        // any other problem of the certificate (bad signature, revoked, wrong purpose...)
        certificate_pin_mismatch,   // the key is not in tls_options::pinned_spki_sha256
        certificate_rejected,       // tls_options::on_untrusted has said no
    };

    // The settings of TLS of one stream
    struct tls_options {
        // false switches every check of the certificate off: anybody on the way can read the traffic. Only for the
        // development and for tests against a server with a self-made certificate.
        bool verify {true};
        // The root certificates of the operating system (the keychain of macOS, the "ROOT" store of Windows, the
        // folders of OpenSSL on Linux; SSL_CERT_FILE and SSL_CERT_DIR are also used)
        bool use_system_store {true};
        std::string ca_file;        // more trusted roots: a PEM file
        std::string ca_path;        // more trusted roots: a folder prepared by "openssl rehash"
        // The lists of revoked certificates (PEM or DER; several of them in one file). The certificate of the server
        // must not be named by one of them. A revocation check that cannot be done (no CRL of the issuer) is not a
        // check that has passed: the handshake fails.
        std::string crl_file;
        // Asks for the revocation of the certificate of the server by the lists of crl_file; without the file the check
        // cannot be done and async_connect ends with asio::error::invalid_argument
        bool check_revocation {false};
        // S7: also take the CRLs named by the CRL Distribution Points extension of the certificate (file:// and
        // http://). The file is downloaded during the handshake (with revocation_timeout) and cached.
        bool check_crl_distribution_points {false};
        // Allow file:// URIs in the CRL Distribution Points / AIA OCSP of the certificate of the server. Off by
        // default: a certificate from the network must not make the client read local files. file:// is still allowed
        // in the explicitly configured ocsp_responder.
        bool allow_local_urls {false};
        // S7: check the certificate by OCSP. A stapled response is used first (ocsp_stapling asks the server for it);
        // without one the request goes to ocsp_responder or to the OCSP URI of the certificate's AIA extension.
        // verify must be on for the check to have a trust store to verify the responder with.
        bool check_ocsp {false};
        bool ocsp_stapling {true};
        std::string ocsp_responder;                 // overrides the AIA URI, e.g. "http://ocsp.example.com"
        std::chrono::milliseconds revocation_timeout {2000};   // of one CRL-DP or OCSP HTTP request
        // The name the certificate must have, if it is not the host that is connected (e.g. the host is an IP address)
        std::string expected_host;
        tls_version min_version {tls_version::tls1_2};
        std::string ciphers;        // TLS 1.2, OpenSSL syntax; empty: the default of OpenSSL
        std::string ciphersuites;   // TLS 1.3, OpenSSL syntax; empty: the default of OpenSSL
        // The certificate of the client (mutual TLS of the corporate servers): PEM files and the password of the key
        std::string client_cert;
        std::string client_key;
        std::string client_key_password;
        // Certificates (certificate_info::sha256) that are accepted even when the check fails: the certificates that
        // the user has once accepted ("remember this certificate")
        std::vector<std::string> trusted_sha256;
        // If it is not empty, one of the certificates of the chain must have one of these keys
        // (certificate_info::spki_sha256), also when verify is false
        std::vector<std::string> pinned_spki_sha256;
        // Asked when the check fails and the certificate is not in trusted_sha256: true accepts it for this
        // connection. It is called inside of the handshake and must not block; a program that asks the user rejects
        // here, shows tcp_stream::tls_failure() and connects again with the fingerprint in trusted_sha256.
        std::function<bool(const certificate_info& certificate, const boost::system::error_code& reason)> on_untrusted;
    };

    // Drops the parsed CRLs and the downloaded CRL/OCSP responses kept in memory (the next handshake reads them again)
    void clear_crl_cache();

    // Why the last handshake has failed
    struct tls_failure {
        boost::system::error_code error;
        std::string reason;                 // the text of OpenSSL, e.g. "certificate has expired"
        certificate_info certificate;       // the certificate that has failed the check
    };

    // ------------------------------------------------------------------ errors
    class tls_category_impl final : public boost::system::error_category {
    public:
        [[nodiscard]] const char* name() const noexcept override { return "ashprenger.stream.tls"; }
        [[nodiscard]] std::string message(const int value) const override {
            switch (static_cast<tls_errc>(value)) {
                case tls_errc::certificate_untrusted: return "The certificate of the server is issued by an unknown or untrusted authority.";
                case tls_errc::certificate_expired: return "The certificate of the server has expired.";
                case tls_errc::certificate_not_yet_valid: return "The certificate of the server is not valid yet.";
                case tls_errc::certificate_self_signed: return "The certificate of the server is self-signed.";
                case tls_errc::certificate_name_mismatch: return "The certificate belongs to another server.";
                case tls_errc::certificate_invalid: return "The certificate of the server is invalid.";
                case tls_errc::certificate_pin_mismatch: return "The key of the server is not one of the pinned keys.";
                case tls_errc::certificate_rejected: return "The certificate of the server has been rejected.";
            }
            return "Unknown TLS error.";
        }
    };

    inline const boost::system::error_category& tls_category() {
        static const tls_category_impl instance;
        return instance;
    }

    inline boost::system::error_code make_error_code(const tls_errc code) {
        return {static_cast<int>(code), tls_category()};
    }
}

template <>
struct boost::system::is_error_code_enum<ashprenger::streams::tls_errc> : std::true_type {};

namespace ashprenger::streams::tls_detail {

    // The error of the check of OpenSSL (X509_V_ERR_...) as a reason
    inline tls_errc from_verify_error(const long error) {
        switch (error) {
            case X509_V_ERR_CERT_HAS_EXPIRED: return tls_errc::certificate_expired;
            case X509_V_ERR_CERT_NOT_YET_VALID: return tls_errc::certificate_not_yet_valid;
            case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:
            case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN: return tls_errc::certificate_self_signed;
            case X509_V_ERR_HOSTNAME_MISMATCH:
            case X509_V_ERR_IP_ADDRESS_MISMATCH: return tls_errc::certificate_name_mismatch;
            case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT:
            case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
            case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE:
            case X509_V_ERR_CERT_UNTRUSTED: return tls_errc::certificate_untrusted;
            // The revocation check: the certificate is named by a CRL, or the CRL of its issuer is not at hand
            // (a check that cannot be done is not a check that has passed)
            case X509_V_ERR_CERT_REVOKED:
            case X509_V_ERR_UNABLE_TO_GET_CRL:
            case X509_V_ERR_UNABLE_TO_GET_CRL_ISSUER: return tls_errc::certificate_invalid;
            default: return tls_errc::certificate_invalid;
        }
    }

    inline std::string hex(const unsigned char* data, const std::size_t size) {
        static constexpr char digits[] = "0123456789abcdef";
        std::string result;
        result.reserve(size * 2);
        for (std::size_t i = 0; i < size; ++i) {
            result.push_back(digits[data[i] >> 4]);
            result.push_back(digits[data[i] & 15]);
        }
        return result;
    }

    // Lowercase, without ':' and spaces: "AB:CD" and "abcd" are the same fingerprint
    inline std::string normalize_fingerprint(const std::string& text) {
        std::string result;
        for (const char c : text)
            if (std::isxdigit(static_cast<unsigned char>(c)))
                result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        return result;
    }

    inline bool contains_fingerprint(const std::vector<std::string>& list, const std::string& fingerprint) {
        return std::ranges::any_of(list, [&](const std::string& item) { return normalize_fingerprint(item) == fingerprint; });
    }

    inline std::string sha256(const unsigned char* data, const std::size_t size) {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int length = 0;
        if (EVP_Digest(data, size, digest, &length, EVP_sha256(), nullptr) != 1) return {};
        return hex(digest, length);
    }

    inline std::string print(const std::function<int(BIO*)>& printer) {
        BIO* bio = BIO_new(BIO_s_mem());
        if (!bio) return {};
        std::string result;
        if (printer(bio) > 0) {
            char* data = nullptr;
            const long size = BIO_get_mem_data(bio, &data);
            if (size > 0) result.assign(data, static_cast<std::size_t>(size));
        }
        BIO_free(bio);
        return result;
    }

    inline std::string spki_sha256(X509* cert) {
        unsigned char* der = nullptr;
        const int size = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(cert), &der);
        if (size <= 0) return {};
        auto result = sha256(der, static_cast<std::size_t>(size));
        OPENSSL_free(der);
        return result;
    }

    inline certificate_info describe(X509* cert) {
        certificate_info info;
        if (!cert) return info;
        info.subject = print([cert](BIO* bio) { return X509_NAME_print_ex(bio, X509_get_subject_name(cert), 0, XN_FLAG_RFC2253); });
        info.issuer = print([cert](BIO* bio) { return X509_NAME_print_ex(bio, X509_get_issuer_name(cert), 0, XN_FLAG_RFC2253); });
        info.not_before = print([cert](BIO* bio) { return ASN1_TIME_print(bio, X509_get0_notBefore(cert)); });
        info.not_after = print([cert](BIO* bio) { return ASN1_TIME_print(bio, X509_get0_notAfter(cert)); });
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int length = 0;
        if (X509_digest(cert, EVP_sha256(), digest, &length) == 1) info.sha256 = hex(digest, length);
        info.spki_sha256 = spki_sha256(cert);
        return info;
    }

    // The errors of the check that mean "the certificate is not to be used any more", not just "it is not trusted yet"
    inline bool is_revocation_error(const long error) {
        return error == X509_V_ERR_CERT_REVOKED || error == X509_V_ERR_UNABLE_TO_GET_CRL ||
            error == X509_V_ERR_UNABLE_TO_GET_CRL_ISSUER;
    }

    // S7: a parsed CRL and the caches of the files and of the downloaded URLs. A CRL is parsed once and added to
    // every store by reference; a file is read again only when its size or its modification time has changed.
    using crl_ptr = std::shared_ptr<X509_CRL>;

    inline std::vector<crl_ptr> parse_crls(const std::string& bytes) {
        std::vector<crl_ptr> result;
        if (bytes.empty()) return result;
        if (BIO* bio = BIO_new_mem_buf(bytes.data(), static_cast<int>(bytes.size()))) {
            while (X509_CRL* crl = PEM_read_bio_X509_CRL(bio, nullptr, nullptr, nullptr))
                result.emplace_back(crl, X509_CRL_free);
            ERR_clear_error();
            BIO_free(bio);
        }
        if (!result.empty()) return result;
        if (BIO* bio = BIO_new_mem_buf(bytes.data(), static_cast<int>(bytes.size()))) {
            X509_CRL* crl = d2i_X509_CRL_bio(bio, nullptr);
            BIO_free(bio);
            if (crl) {
                result.emplace_back(crl, X509_CRL_free);
                ERR_clear_error();
            }
        }
        return result;
    }

    struct crl_cache_entry {
        std::string stamp;
        std::time_t loaded {0};
        std::vector<crl_ptr> crls;
    };

    inline std::mutex& crl_cache_mutex() {
        static std::mutex mutex;
        return mutex;
    }

    inline std::unordered_map<std::string, crl_cache_entry>& crl_file_cache() {
        static std::unordered_map<std::string, crl_cache_entry> cache;
        return cache;
    }

    inline std::unordered_map<std::string, crl_cache_entry>& crl_url_cache() {
        static std::unordered_map<std::string, crl_cache_entry> cache;
        return cache;
    }

    inline std::string file_stamp(const std::string& path) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(path, ec);
        if (ec) return {};
        const auto time = std::filesystem::last_write_time(path, ec);
        if (ec) return {};
        return std::to_string(static_cast<unsigned long long>(size)) + ":" +
            std::to_string(static_cast<long long>(time.time_since_epoch().count()));
    }

    inline constexpr std::size_t max_download_size = 16u * 1024u * 1024u;

    inline std::string read_whole_file(const std::string& path, const std::size_t max_size = max_download_size) {
        std::ifstream file(path, std::ios::binary);
        if (!file) return {};
        std::string result;
        std::array<char, 8192> buffer{};
        while (file) {
            file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto count = file.gcount();
            if (count <= 0) break;
            if (result.size() + static_cast<std::size_t>(count) > max_size) return {};
            result.append(buffer.data(), static_cast<std::size_t>(count));
        }
        return result;
    }

    inline void clear_crl_cache_impl() {
        std::lock_guard lock(crl_cache_mutex());
        crl_file_cache().clear();
        crl_url_cache().clear();
    }

    // Adds the lists of revoked certificates of the file (PEM, several of them, or DER, one) to the store of the check
    inline bool add_crls(X509_STORE* store, const std::string& file) {
        if (!store || file.empty()) return false;
        std::vector<crl_ptr> crls;
        {
            std::lock_guard lock(crl_cache_mutex());
            auto& entry = crl_file_cache()[file];
            const auto stamp = file_stamp(file);
            if (stamp.empty()) return false;
            if (entry.stamp != stamp) {
                entry.crls = parse_crls(read_whole_file(file));
                entry.stamp = stamp;
            }
            crls = entry.crls;
        }
        bool added = false;
        for (const auto& crl : crls)
            if (X509_STORE_add_crl(store, crl.get()) == 1) added = true;
        ERR_clear_error();
        return added;
    }

    // ---------------------------------------------------------------- S7: HTTP(S) for CRL-DP and OCSP
    struct http_address {
        bool local {false};
        std::string host;
        std::string port {"80"};
        std::string path {"/"};
        std::string file;
    };

    inline bool http_component_valid(const std::string_view text) noexcept {
        return !text.empty() && std::all_of(text.begin(), text.end(), [](const unsigned char c) {
            return c > 0x20 && c != 0x7F;
        });
    }

    inline bool http_port_valid(const std::string_view port) noexcept {
        if (port.empty() || port.size() > 5) return false;
        unsigned value = 0;
        for (const char c : port) {
            if (c < '0' || c > '9') return false;
            value = value * 10 + static_cast<unsigned>(c - '0');
        }
        return value != 0 && value <= 65535;
    }

    inline http_address parse_http_url(const std::string_view url) {
        http_address result;
        if (url.starts_with("file://")) {
            result.local = true;
            std::string_view path = url.substr(7);
            if (path.starts_with("localhost/")) path.remove_prefix(9);
            if (path.empty() || std::any_of(path.begin(), path.end(), [](const unsigned char c) {
                    return c < 0x20 || c == 0x7F;
                }))
                return {};
            result.file = std::string(path);
            return result;
        }
        if (!url.starts_with("http://")) return result;
        std::string_view rest = url.substr(7);
        const auto slash = rest.find('/');
        std::string_view authority = slash == std::string_view::npos ? rest : rest.substr(0, slash);
        result.path = slash == std::string_view::npos ? "/" : std::string(rest.substr(slash));
        if (authority.starts_with('[')) {
            const auto close = authority.find(']');
            if (close == std::string_view::npos) return {};
            result.host = std::string(authority.substr(1, close - 1));
            if (close + 1 < authority.size()) {
                if (authority[close + 1] != ':') return {};
                result.port = std::string(authority.substr(close + 2));
            }
        } else if (const auto colon = authority.rfind(':'); colon != std::string_view::npos && authority.find(':') == colon) {
            result.host = std::string(authority.substr(0, colon));
            result.port = std::string(authority.substr(colon + 1));
        } else
            result.host = std::string(authority);
        if (!http_component_valid(result.host) || !http_port_valid(result.port) || !http_component_valid(result.path))
            return {};
        return result;
    }

    inline std::string decode_chunked(const std::string_view text) {
        std::string result;
        std::size_t pos = 0;
        while (pos < text.size()) {
            const auto line_end = text.find("\r\n", pos);
            if (line_end == std::string_view::npos) break;
            const auto line = text.substr(pos, line_end - pos);
            std::size_t length = 0;
            const auto [ptr, ec] = std::from_chars(line.data(), line.data() + line.size(), length, 16);
            (void) ptr;
            if (ec != std::errc{}) break;
            pos = line_end + 2;
            if (length == 0) break;
            const auto available = text.size() - pos;
            result.append(text.substr(pos, std::min(length, available)));
            if (length > available) break;       // a truncated chunk: its CRLF and the rest cannot be read
            pos += length;
            if (pos + 2 <= text.size() && text.substr(pos, 2) == "\r\n") pos += 2;
            else if (pos < text.size()) break;
        }
        return result;
    }

    inline std::optional<std::string> http_body(const std::string& raw) {
        const auto split = raw.find("\r\n\r\n");
        if (split == std::string::npos) return std::nullopt;
        const std::string_view status(raw.data(), split);
        const auto space = status.find(' ');
        if (space == std::string_view::npos) return std::nullopt;
        int code = 0;
        const auto [ptr, ec] = std::from_chars(status.data() + space + 1, status.data() + status.size(), code);
        (void) ptr;
        if (ec != std::errc{} || code < 200 || code >= 300) return std::nullopt;
        std::string_view body(raw.data() + split + 4, raw.size() - split - 4);
        std::string lower(raw.substr(0, split));
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower.find("\r\ntransfer-encoding: chunked") != std::string::npos)
            return decode_chunked(body);
        if (const auto length_at = lower.find("\r\ncontent-length:"); length_at != std::string::npos) {
            auto start = length_at + 17;        // after "\r\ncontent-length:"
            while (start < lower.size() && (lower[start] == ' ' || lower[start] == '\t')) ++start;
            const auto end = lower.find("\r\n", start);
            std::size_t length = body.size();
            const auto [lptr, lec] = std::from_chars(lower.data() + start,
                lower.data() + (end == std::string::npos ? lower.size() : end), length);
            (void) lptr;
            if (lec == std::errc{} && length <= body.size()) body = body.substr(0, length);
        }
        return std::string(body);
    }

    // One HTTP request; the returned body is copied. https:// is not implemented here: CRL-DP and OCSP responders
    // are http:// or file:// (the tests and most CAs).
    inline std::optional<std::string> http_exchange(const std::string& url, const std::string& method,
        const std::string& body, const std::string& content_type, const std::chrono::milliseconds timeout,
        const bool allow_local_file = false) {
        const auto address = parse_http_url(url);
        if (address.local) {
            if (!allow_local_file) return std::nullopt;
            auto bytes = read_whole_file(address.file);
            if (bytes.empty()) return std::nullopt;
            return bytes;
        }
        if (address.host.empty()) return std::nullopt;

        namespace asio = boost::asio;
        asio::io_context io;
        asio::ip::tcp::resolver resolver(io);
        asio::ip::tcp::socket socket(io);
        asio::steady_timer timer(io, timeout);
        bool failed = false;
        bool timed_out = false;
        timer.async_wait([&](const boost::system::error_code& ec) {
            if (ec) return;
            timed_out = true;
            resolver.cancel();
            boost::system::error_code ignored;
            socket.close(ignored);     // NOLINT(*-unused-return-value)
            io.stop();
        });

        const bool ipv6 = address.host.find(':') != std::string::npos;
        std::string request = method + " " + address.path + " HTTP/1.1\r\nHost: ";
        request += ipv6 ? "[" + address.host + "]" : address.host;
        if (address.port != "80") request += ":" + address.port;
        request += "\r\nConnection: close\r\nUser-Agent: ashprenger\r\n";
        if (method == "POST")
            request += "Content-Type: " + content_type + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
        request += "\r\n";
        if (method == "POST") request += body;

        std::string response;
        std::array<char, 8192> chunk{};
        std::function<void()> read_more;
        read_more = [&] {
            socket.async_read_some(asio::buffer(chunk), [&](const boost::system::error_code& ec, const std::size_t bytes) {
                if (bytes > 0) response.append(chunk.data(), bytes);
                if (ec == asio::error::eof) {
                    io.stop();
                    return;
                }
                if (ec || response.size() > max_download_size) {
                    failed = true;
                    io.stop();
                    return;
                }
                read_more();
            });
        };
        resolver.async_resolve(address.host, address.port,
            [&](const boost::system::error_code& ec, const asio::ip::tcp::resolver::results_type& results) {
                if (ec) {
                    failed = true;
                    io.stop();
                    return;
                }
                asio::async_connect(socket, results, [&](const boost::system::error_code& connect_ec, const asio::ip::tcp::endpoint&) {
                    if (connect_ec) {
                        failed = true;
                        io.stop();
                        return;
                    }
                    const auto text = std::make_shared<const std::string>(request);
                    asio::async_write(socket, asio::buffer(*text), [&, text](const boost::system::error_code& write_ec, std::size_t) {
                        if (write_ec) {
                            failed = true;
                            io.stop();
                            return;
                        }
                        read_more();
                    });
                });
            });
        io.run();
        timer.cancel();
        if (failed || timed_out) return std::nullopt;
        return http_body(response);
    }

    inline std::optional<std::string> http_get(const std::string& url, const std::chrono::milliseconds timeout,
        const bool allow_local_file = false) {
        return http_exchange(url, "GET", {}, {}, timeout, allow_local_file);
    }

    inline std::optional<std::string> http_post(const std::string& url, const std::string& body,
        const std::string& content_type, const std::chrono::milliseconds timeout,
        const bool allow_local_file = false) {
        return http_exchange(url, "POST", body, content_type, timeout, allow_local_file);
    }

    inline constexpr std::size_t max_crl_urls_per_certificate = 8;
    inline constexpr std::size_t max_crl_url_cache_entries = 256;

    // The parsed CRLs of one URL; a successful download is kept for an hour
    inline std::vector<crl_ptr> load_url_crls(const std::string& url, const std::chrono::milliseconds timeout,
        const bool allow_local_file = false) {
        {
            std::lock_guard lock(crl_cache_mutex());
            const auto it = crl_url_cache().find(url);
            if (it != crl_url_cache().end() && std::time(nullptr) - it->second.loaded < 3600 && !it->second.crls.empty())
                return it->second.crls;
        }
        auto bytes = http_get(url, timeout, allow_local_file);
        std::vector<crl_ptr> crls;
        if (bytes) crls = parse_crls(*bytes);
        if (!crls.empty()) {
            std::lock_guard lock(crl_cache_mutex());
            auto& cache = crl_url_cache();
            const auto now = std::time(nullptr);
            if (!cache.contains(url) && cache.size() >= max_crl_url_cache_entries) {
                for (auto it = cache.begin(); it != cache.end();) {
                    if (now - it->second.loaded >= 3600) it = cache.erase(it);
                    else ++it;
                }
                while (!cache.empty() && cache.size() >= max_crl_url_cache_entries) {
                    auto oldest = cache.begin();
                    for (auto it = cache.begin(); it != cache.end(); ++it)
                        if (it->second.loaded < oldest->second.loaded) oldest = it;
                    cache.erase(oldest);
                }
            }
            auto& entry = cache[url];
            entry.crls = crls;
            entry.loaded = now;
        }
        return crls;
    }

    // S7: fetch the CRLs named by the CDP extension of the certificate and add them to the store. The return value is
    // true when at least one CRL has been added. At most max_crl_urls_per_certificate URLs are fetched and the whole
    // fetch of one certificate is limited by timeout.
    inline bool fetch_crls_for_certificate(X509* certificate, X509_STORE* store, const std::chrono::milliseconds timeout,
        const bool allow_local_urls = false) {
        if (!certificate || !store) return false;
        auto* points = static_cast<CRL_DIST_POINTS*>(X509_get_ext_d2i(certificate, NID_crl_distribution_points, nullptr, nullptr));
        if (!points) return false;
        const auto deadline = std::chrono::steady_clock::now() + std::max(timeout, std::chrono::milliseconds::zero());
        std::size_t fetched = 0;
        bool added = false;
        bool limit_reached = false;
        for (int i = 0; i < sk_DIST_POINT_num(points) && !limit_reached; ++i) {
            DIST_POINT* point = sk_DIST_POINT_value(points, i);
            if (!point || !point->distpoint || point->distpoint->type != 0) continue;
            const auto* names = point->distpoint->name.fullname;
            if (!names) continue;
            for (int j = 0; j < sk_GENERAL_NAME_num(names); ++j) {
                const GENERAL_NAME* name = sk_GENERAL_NAME_value(names, j);
                if (!name || name->type != GEN_URI) continue;
                const ASN1_IA5STRING* uri = name->d.uniformResourceIdentifier;
                if (!uri) continue;
                const std::string url(reinterpret_cast<const char*>(ASN1_STRING_get0_data(uri)),
                    static_cast<std::size_t>(ASN1_STRING_length(uri)));
                if (!allow_local_urls && url.starts_with("file://")) continue;
                if (fetched >= max_crl_urls_per_certificate) {
                    limit_reached = true;
                    break;
                }
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) {
                    limit_reached = true;
                    break;
                }
                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
                if (remaining.count() <= 0) {
                    limit_reached = true;
                    break;
                }
                ++fetched;
                for (const auto& crl : load_url_crls(url, remaining, allow_local_urls)) {
                    if (X509_STORE_add_crl(store, crl.get()) == 1) added = true;
                    ERR_clear_error();
                }
            }
        }
        CRL_DIST_POINTS_free(points);
        return added;
    }

    inline X509* find_issuer(X509* leaf, STACK_OF(X509)* chain, X509_STORE* store) {
        if (!leaf) return nullptr;
        const auto matches = [leaf](X509* candidate) {
            return candidate && candidate != leaf && X509_check_issued(candidate, leaf) == X509_V_OK;
        };
        if (chain)
            for (int i = 0; i < sk_X509_num(chain); ++i) {
                X509* candidate = sk_X509_value(chain, i);
                if (matches(candidate)) {
                    X509_up_ref(candidate);
                    return candidate;
                }
            }
        if (store) {
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
            STACK_OF(X509)* certs = X509_STORE_get1_all_certs(store);
            if (certs) {
                for (int i = 0; i < sk_X509_num(certs); ++i) {
                    X509* candidate = sk_X509_value(certs, i);
                    if (matches(candidate)) {
                        X509_up_ref(candidate);
                        sk_X509_pop_free(certs, X509_free);
                        return candidate;
                    }
                }
                sk_X509_pop_free(certs, X509_free);
            }
#else
            X509_STORE_lock(store);
            STACK_OF(X509_OBJECT)* objects = X509_STORE_get0_objects(store);
            for (int i = 0; objects && i < sk_X509_OBJECT_num(objects); ++i) {
                X509* candidate = X509_OBJECT_get0_X509(sk_X509_OBJECT_value(objects, i));
                if (matches(candidate)) {
                    X509_up_ref(candidate);
                    X509_STORE_unlock(store);
                    return candidate;
                }
            }
            X509_STORE_unlock(store);
#endif
        }
        return nullptr;
    }

    inline std::string ocsp_url_of(X509* certificate) {
        if (!certificate) return {};
        auto* access = static_cast<STACK_OF(ACCESS_DESCRIPTION)*>(X509_get_ext_d2i(certificate, NID_info_access, nullptr, nullptr));
        if (!access) return {};
        std::string result;
        for (int i = 0; i < sk_ACCESS_DESCRIPTION_num(access); ++i) {
            ACCESS_DESCRIPTION* description = sk_ACCESS_DESCRIPTION_value(access, i);
            if (!description || OBJ_obj2nid(description->method) != NID_ad_OCSP || !description->location) continue;
            if (description->location->type != GEN_URI) continue;
            const ASN1_IA5STRING* uri = description->location->d.uniformResourceIdentifier;
            if (!uri) continue;
            result.assign(reinterpret_cast<const char*>(ASN1_STRING_get0_data(uri)),
                static_cast<std::size_t>(ASN1_STRING_length(uri)));
            break;
        }
        AUTHORITY_INFO_ACCESS_free(access);
        return result;
    }

    // Verifies one OCSP response of the certificate (stapled or downloaded). Sets revoked for a revoked certificate.
    inline bool verify_ocsp_response(X509* leaf, STACK_OF(X509)* chain, X509_STORE* store,
        const unsigned char* data, const long len, bool& revoked, std::string& reason) {
        revoked = false;
        if (!leaf || !store || !data || len <= 0) {
            reason = "The OCSP response is empty.";
            return false;
        }
        const unsigned char* cursor = data;
        OCSP_RESPONSE* response = d2i_OCSP_RESPONSE(nullptr, &cursor, len);
        if (!response) {
            reason = "The OCSP response cannot be parsed.";
            return false;
        }
        bool ok = false;
        OCSP_BASICRESP* basic = nullptr;
        X509* issuer = nullptr;
        if (OCSP_response_status(response) != OCSP_RESPONSE_STATUS_SUCCESSFUL) {
            reason = std::string("The OCSP responder has answered: ") + OCSP_response_status_str(OCSP_response_status(response)) + ".";
        } else if (!(basic = OCSP_response_get1_basic(response))) {
            reason = "The OCSP response has no basic response.";
        } else {
            issuer = find_issuer(leaf, chain, store);
            if (!issuer) {
                reason = "The issuer certificate of the server is not known for OCSP.";
            } else {
                STACK_OF(X509)* certs = sk_X509_new_null();
                if (chain)
                    for (int i = 0; i < sk_X509_num(chain); ++i) sk_X509_push(certs, sk_X509_value(chain, i));
                sk_X509_push(certs, issuer);
                const int verified = OCSP_basic_verify(basic, certs, store, 0);
                sk_X509_free(certs);
                if (verified <= 0) {
                    reason = "The signature of the OCSP response is not trusted.";
                } else {
                    const EVP_MD* digests[] = {EVP_sha1(), EVP_sha224(), EVP_sha256(), EVP_sha384(), EVP_sha512()};
                    OCSP_SINGLERESP* matched = nullptr;
                    for (int i = 0; i < OCSP_resp_count(basic) && !matched; ++i) {
                        OCSP_SINGLERESP* single = OCSP_resp_get0(basic, i);
                        const OCSP_CERTID* single_id = single ? OCSP_SINGLERESP_get0_id(single) : nullptr;
                        if (!single_id) continue;
                        for (const EVP_MD* digest : digests) {
                            if (!digest) continue;
                            OCSP_CERTID* candidate = OCSP_cert_to_id(digest, leaf, issuer);
                            if (!candidate) continue;
                            const bool same = OCSP_id_cmp(candidate, single_id) == 0;
                            OCSP_CERTID_free(candidate);
                            if (same) {
                                matched = single;
                                break;
                            }
                        }
                    }
                    if (!matched) {
                        reason = "The OCSP response does not contain the certificate.";
                    } else {
                        int reason_code = 0;
                        ASN1_GENERALIZEDTIME* revoked_at = nullptr;
                        ASN1_GENERALIZEDTIME* this_update = nullptr;
                        ASN1_GENERALIZEDTIME* next_update = nullptr;
                        const int status = OCSP_single_get0_status(matched, &reason_code, &revoked_at, &this_update, &next_update);
                        if (status < 0) {
                            reason = "The OCSP response cannot be read.";
                        } else if (!OCSP_check_validity(this_update, next_update, 300, -1)) {
                            reason = "The OCSP response is not valid at this time.";
                        } else if (status == V_OCSP_CERTSTATUS_REVOKED) {
                            revoked = true;
                            reason = "The certificate has been revoked by OCSP.";
                        } else if (status == V_OCSP_CERTSTATUS_GOOD) {
                            ok = true;
                        } else {
                            reason = "The OCSP responder does not know the certificate (unknown status).";
                        }
                    }
                }
            }
        }
        if (issuer) X509_free(issuer);
        if (basic) OCSP_BASICRESP_free(basic);
        OCSP_RESPONSE_free(response);
        ERR_clear_error();
        return ok;
    }

    // S7: OCSP of the server: a stapled response first, then a request to the configured or AIA responder
    inline bool verify_ocsp_server(SSL* ssl, X509* leaf, STACK_OF(X509)* chain, X509_STORE* store,
        const tls_options& options, bool& revoked, std::string& reason) {
        unsigned char* stapled = nullptr;
        const long stapled_len = SSL_get_tlsext_status_ocsp_resp(ssl, &stapled);
        if (stapled_len > 0 && stapled)
            return verify_ocsp_response(leaf, chain, store, stapled, stapled_len, revoked, reason);

        const bool from_certificate = options.ocsp_responder.empty();
        const std::string url = from_certificate ? ocsp_url_of(leaf) : options.ocsp_responder;
        if (url.empty()) {
            reason = "The OCSP responder of the certificate is not known.";
            return false;
        }
        if (from_certificate && url.starts_with("file://") && !options.allow_local_urls) {
            reason = "The OCSP responder of the certificate names a local file.";
            return false;
        }
        X509* issuer = find_issuer(leaf, chain, store);
        if (!issuer) {
            reason = "The issuer certificate of the server is not known for OCSP.";
            return false;
        }
        OCSP_REQUEST* request = OCSP_REQUEST_new();
        if (!request) {
            X509_free(issuer);
            reason = "The OCSP request cannot be built.";
            return false;
        }
        OCSP_CERTID* id = OCSP_cert_to_id(EVP_sha1(), leaf, issuer);
        X509_free(issuer);
        if (!id) {
            OCSP_REQUEST_free(request);
            reason = "The OCSP certificate id cannot be built.";
            return false;
        }
        OCSP_request_add0_id(request, id);
        const int size = i2d_OCSP_REQUEST(request, nullptr);
        if (size <= 0) {
            OCSP_REQUEST_free(request);
            reason = "The OCSP request cannot be encoded.";
            return false;
        }
        std::string encoded(static_cast<std::size_t>(size), '\0');
        auto* cursor = reinterpret_cast<unsigned char*>(encoded.data());
        i2d_OCSP_REQUEST(request, &cursor);
        OCSP_REQUEST_free(request);
        auto response = http_post(url, encoded, "application/ocsp-request", options.revocation_timeout,
            !from_certificate || options.allow_local_urls);
        if (!response) {
            reason = "The OCSP responder did not answer.";
            return false;
        }
        return verify_ocsp_response(leaf, chain, store, reinterpret_cast<const unsigned char*>(response->data()),
            static_cast<long>(response->size()), revoked, reason);
    }

    inline X509* peer_certificate(SSL* ssl) {
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
        return SSL_get1_peer_certificate(ssl);
#else
        return SSL_get_peer_certificate(ssl);
#endif
    }

    inline void add_der(X509_STORE* store, const unsigned char* data, const long size) {
        if (X509* cert = d2i_X509(nullptr, &data, size)) {
            X509_STORE_add_cert(store, cert);      // a duplicate is not an error worth to report
            X509_free(cert);
        }
    }

    // The roots of the operating system that OpenSSL does not find itself
    inline void add_platform_roots([[maybe_unused]] X509_STORE* store) {
#if defined(ASHPRENGER_STREAM_MACOS_ROOTS)
        const auto add_array = [store](CFArrayRef certs) {
            for (CFIndex i = 0; i < CFArrayGetCount(certs); ++i) {
                const auto cert = static_cast<SecCertificateRef>(const_cast<void*>(CFArrayGetValueAtIndex(certs, i)));
                if (const CFDataRef der = SecCertificateCopyData(cert)) {
                    add_der(store, CFDataGetBytePtr(der), static_cast<long>(CFDataGetLength(der)));
                    CFRelease(der);
                }
            }
        };
        CFArrayRef anchors = nullptr;
        if (SecTrustCopyAnchorCertificates(&anchors) == errSecSuccess && anchors) {
            add_array(anchors);
            CFRelease(anchors);
        }
        // The roots that the administrator or the user has added (e.g. of a company)
        for (const auto domain : {kSecTrustSettingsDomainAdmin, kSecTrustSettingsDomainUser}) {
            CFArrayRef certs = nullptr;
            if (SecTrustSettingsCopyCertificates(domain, &certs) == errSecSuccess && certs) {
                add_array(certs);
                CFRelease(certs);
            }
        }
#elif defined(ASHPRENGER_STREAM_WINDOWS_ROOTS)
        if (const HCERTSTORE system = CertOpenSystemStoreW(0, L"ROOT")) {
            PCCERT_CONTEXT cert = nullptr;
            while ((cert = CertEnumCertificatesInStore(system, cert)) != nullptr)
                add_der(store, cert->pbCertEncoded, static_cast<long>(cert->cbCertEncoded));
            CertCloseStore(system, 0);
        }
#endif
    }

    // The store of the roots of the system is made once (it takes tens of milliseconds) and shared by all contexts
    inline X509_STORE* system_store() {
        static X509_STORE* store = nullptr;
        static std::once_flag once;
        std::call_once(once, [] {
            store = X509_STORE_new();
            if (!store) return;
            X509_STORE_set_default_paths(store);    // the folders of OpenSSL, SSL_CERT_FILE, SSL_CERT_DIR
            add_platform_roots(store);
        });
        return store;
    }

    // A copy of the roots of the system that can be extended
    inline void copy_system_roots(X509_STORE* target) {
        X509_STORE* source = system_store();
        if (!source) return;
        X509_STORE_set_default_paths(target);
#if OPENSSL_VERSION_NUMBER >= 0x30300000L
        const auto objects = X509_STORE_get1_objects(source);
        if (!objects) return;
        for (int i = 0; i < sk_X509_OBJECT_num(objects); ++i)
            if (X509* cert = X509_OBJECT_get0_X509(sk_X509_OBJECT_value(objects, i)))
                X509_STORE_add_cert(target, cert);
        sk_X509_OBJECT_pop_free(objects, X509_OBJECT_free);
#else
        X509_STORE_lock(source);
        const auto objects = X509_STORE_get0_objects(source);
        for (int i = 0; objects && i < sk_X509_OBJECT_num(objects); ++i)
            if (X509* cert = X509_OBJECT_get0_X509(sk_X509_OBJECT_value(objects, i)))
                X509_STORE_add_cert(target, cert);
        X509_STORE_unlock(source);
#endif
    }
}

namespace ashprenger::streams {
    inline void clear_crl_cache() {
        tls_detail::clear_crl_cache_impl();
    }
}

#endif //ASHPRENGER_STREAM_TLS_HPP