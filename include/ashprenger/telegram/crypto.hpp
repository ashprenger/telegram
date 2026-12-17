// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Cryptographic primitives used by the library: HMAC-SHA256, hex/base64url, constant-time comparison and Ed25519
// verification (OpenSSL).

#ifndef ASHPRENGER_TELEGRAM_CRYPTO_HPP
#define ASHPRENGER_TELEGRAM_CRYPTO_HPP

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

namespace ashprenger::telegram::detail {

    // HMAC-SHA256 as raw bytes (32 bytes); used for the Mini App initData hash and the Webhook secret check
    inline std::string hmac_sha256(const std::string_view key, const std::string_view data) {
        if (key.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::invalid_argument("hmac_sha256: key is too large");
        std::array<unsigned char, EVP_MAX_MD_SIZE> digest {};
        unsigned int length = 0;
        const unsigned char* result = HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
            reinterpret_cast<const unsigned char*>(data.data()), data.size(), digest.data(), &length);
        if (!result || length == 0) throw std::runtime_error("hmac_sha256: HMAC failed");
        return std::string(reinterpret_cast<const char*>(digest.data()), length);
    }

    // SHA-256 as raw bytes (32 bytes)
    inline std::string sha256(const std::string_view data) {
        std::array<unsigned char, SHA256_DIGEST_LENGTH> digest {};
        SHA256(reinterpret_cast<const unsigned char*>(data.data()), data.size(), digest.data());
        return std::string(reinterpret_cast<const char*>(digest.data()), digest.size());
    }

    // Lowercase hex encoding of arbitrary bytes
    inline std::string hex_encode(const std::string_view bytes) {
        static constexpr char digits[] = "0123456789abcdef";
        std::string result;
        result.reserve(bytes.size() * 2);
        for (const unsigned char c : bytes) {
            result.push_back(digits[c >> 4]);
            result.push_back(digits[c & 0x0F]);
        }
        return result;
    }

    // Decodes lowercase or uppercase hex; returns nullopt on odd length or a non-hex character
    inline std::optional<std::string> hex_decode(const std::string_view text) {
        if (text.size() % 2 != 0) return std::nullopt;
        auto nibble = [](const char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        std::string result;
        result.reserve(text.size() / 2);
        for (std::size_t i = 0; i < text.size(); i += 2) {
            const int high = nibble(text[i]);
            const int low = nibble(text[i + 1]);
            if (high < 0 || low < 0) return std::nullopt;
            result.push_back(static_cast<char>((high << 4) | low));
        }
        return result;
    }

    // Compares two strings without an early exit on the first difference (prevents timing leaks)
    inline bool constant_time_equal(const std::string_view a, const std::string_view b) noexcept {
        if (a.size() != b.size()) return false;
        unsigned char diff = 0;
        for (std::size_t i = 0; i < a.size(); ++i)
            diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
        return diff == 0;
    }

    // Base64url (RFC 4648 section 5) without padding, as used by Telegram signatures
    inline std::string base64url_encode(const std::string_view bytes) {
        static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        std::string result;
        result.reserve((bytes.size() * 4 + 2) / 3);
        std::size_t i = 0;
        while (i + 3 <= bytes.size()) {
            const unsigned b0 = static_cast<unsigned char>(bytes[i]);
            const unsigned b1 = static_cast<unsigned char>(bytes[i + 1]);
            const unsigned b2 = static_cast<unsigned char>(bytes[i + 2]);
            result.push_back(alphabet[(b0 >> 2) & 0x3F]);
            result.push_back(alphabet[((b0 & 0x03) << 4) | ((b1 >> 4) & 0x0F)]);
            result.push_back(alphabet[((b1 & 0x0F) << 2) | ((b2 >> 6) & 0x03)]);
            result.push_back(alphabet[b2 & 0x3F]);
            i += 3;
        }
        if (i < bytes.size()) {
            const unsigned b0 = static_cast<unsigned char>(bytes[i]);
            if (i + 1 == bytes.size()) {
                result.push_back(alphabet[(b0 >> 2) & 0x3F]);
                result.push_back(alphabet[(b0 & 0x03) << 4]);
            } else {
                const unsigned b1 = static_cast<unsigned char>(bytes[i + 1]);
                result.push_back(alphabet[(b0 >> 2) & 0x3F]);
                result.push_back(alphabet[((b0 & 0x03) << 4) | ((b1 >> 4) & 0x0F)]);
                result.push_back(alphabet[(b1 & 0x0F) << 2]);
            }
        }
        return result;
    }

    // Accepts base64url without padding (as Telegram sends signatures) and with '=' padding
    inline std::optional<std::string> base64url_decode(std::string_view text) {
        while (!text.empty() && text.back() == '=') text.remove_suffix(1);
        auto value_of = [](const char c) -> int {
            if (c >= 'A' && c <= 'Z') return c - 'A';
            if (c >= 'a' && c <= 'z') return c - 'a' + 26;
            if (c >= '0' && c <= '9') return c - '0' + 52;
            if (c == '-' || c == '+') return 62;
            if (c == '_' || c == '/') return 63;
            return -1;
        };
        if (text.size() % 4 == 1) return std::nullopt;
        std::string result;
        result.reserve(text.size() * 3 / 4);
        std::uint32_t buffer = 0;
        int bits = 0;
        for (const char c : text) {
            const int value = value_of(c);
            if (value < 0) return std::nullopt;
            buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                result.push_back(static_cast<char>((buffer >> bits) & 0xFF));
            }
        }
        if (bits >= 6) return std::nullopt;
        return result;
    }

    // Verifies an Ed25519 signature. The public key is 32 bytes, the signature is 64 bytes.
    inline bool ed25519_verify(const std::string_view public_key, const std::string_view message,
        const std::string_view signature) {
        if (public_key.size() != 32 || signature.size() != 64) return false;
        EVP_PKEY* key = EVP_PKEY_new_raw_public_key(
            EVP_PKEY_ED25519, nullptr, reinterpret_cast<const unsigned char*>(public_key.data()), public_key.size());
        if (!key) return false;
        EVP_MD_CTX* context = EVP_MD_CTX_new();
        if (!context) {
            EVP_PKEY_free(key);
            return false;
        }
        bool ok = false;
        if (EVP_DigestVerifyInit(context, nullptr, nullptr, nullptr, key) == 1) {
            ok = EVP_DigestVerify(context,
                reinterpret_cast<const unsigned char*>(signature.data()), signature.size(),
                reinterpret_cast<const unsigned char*>(message.data()), message.size()) == 1;
        }
        EVP_MD_CTX_free(context);
        EVP_PKEY_free(key);
        return ok;
    }

    // Cryptographically secure random bytes (OpenSSL RAND_bytes)
    inline std::string random_bytes(const std::size_t count) {
        if (count > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::invalid_argument("random_bytes: count is too large");
        std::string result(count, '\0');
        if (count != 0 &&
            RAND_bytes(reinterpret_cast<unsigned char*>(result.data()), static_cast<int>(count)) != 1) {
            throw std::runtime_error("random_bytes: RAND_bytes failed");
        }
        return result;
    }

} // namespace ashprenger::telegram::detail

#endif //ASHPRENGER_TELEGRAM_CRYPTO_HPP
