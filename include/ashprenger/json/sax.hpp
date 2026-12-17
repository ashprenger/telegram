// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Streaming SAX parser of JSON with a callback handler and bounded memory use.
//
// J14: the streaming SAX parser of JSON. It reads a stream in chunks, builds no tree and reports every value to a
// handler. The numbers are reported as their original text, so an integer bigger than 64 bits loses nothing.

#ifndef ASHPRENGER_JSON_SAX_HPP
#define ASHPRENGER_JSON_SAX_HPP

#include <cstddef>
#include <cstdint>
#include <istream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "value.hpp"
#include "object.hpp"

namespace ashprenger::json {
    // The callbacks are called as the text is read. No tree is built and the stream is read in chunks, so a document
    // of any size can be handled with bounded memory. A string_view given to a callback is valid only while that
    // callback runs; a handler that keeps a text copies it. An exception thrown by a handler ends the parse and
    // reaches the caller. duplicate_keys::error is enforced; with last/first the handler sees every pair as it is.
    class sax_handler {
    public:
        virtual ~sax_handler() = default;
        virtual void on_null() {}
        virtual void on_boolean(bool) {}
        // The exact text of the number: "-0", "1.5e+10", "123456789012345678901234567890"
        virtual void on_number(std::string_view) {}
        virtual void on_string(std::string_view) {}
        virtual void on_object_begin() {}
        virtual void on_object_end() {}
        virtual void on_key(std::string_view) {}
        virtual void on_array_begin() {}
        virtual void on_array_end() {}
    };

    namespace detail {
        struct sax_position {
            std::size_t offset {0};
            std::size_t line {1};
            std::size_t column {1};
        };

        // A source of bytes for the SAX parser: a string_view or a stream read in 64 KiB chunks. The bytes that have
        // been consumed are dropped at every refill, so the memory does not grow with the size of the document.
        class sax_source {
        public:
            explicit sax_source(std::istream& stream, const std::size_t max_bytes = 0)
                : stream_(&stream), max_bytes_(max_bytes) {}
            explicit sax_source(const std::string_view text, const std::size_t max_bytes = 0)
                : view_(text), has_view_(true), max_bytes_(max_bytes) {}

            [[nodiscard]] sax_position where() const { return {offset_, line_, column_}; }

            // The next byte without consuming it (0..255), or -1 at the end
            int peek() {
                if (!has_view_ && pos_ >= buffer_.size() && !refill() && pos_ >= buffer_.size()) return -1;
                if (has_view_) return pos_ < view_.size() ? static_cast<unsigned char>(view_[pos_]) : -1;
                return pos_ < buffer_.size() ? static_cast<unsigned char>(buffer_[pos_]) : -1;
            }

            // Consumes the next byte; -1 at the end
            int get() {
                const int c = peek();
                if (c < 0) return -1;
                ++pos_;
                ++offset_;
                if (c == '\n') {
                    ++line_;
                    column_ = 1;
                } else
                    ++column_;
                if (max_bytes_ != 0 && offset_ > max_bytes_)
                    throw error_parsing("The document is longer than parse_options::max_document_size (" +
                        std::to_string(max_bytes_) + ").", line_, column_, offset_);
                return c;
            }

        private:
            std::istream* stream_ {nullptr};
            std::string_view view_;
            bool has_view_ {false};
            std::string buffer_;
            std::size_t pos_ {0};
            std::size_t offset_ {0};
            std::size_t line_ {1};
            std::size_t column_ {1};
            std::size_t max_bytes_ {0};

            bool refill() {
                if (!stream_ || stream_->eof()) return false;
                char chunk[64 * 1024];
                stream_->read(chunk, static_cast<std::streamsize>(sizeof chunk));
                const auto count = stream_->gcount();
                if (count <= 0) return false;
                buffer_.assign(chunk, static_cast<std::size_t>(count));
                pos_ = 0;
                return true;
            }
        };

        // A fixed-size fingerprint of a key for duplicate detection: the parser keeps one of these instead of the key
        // text, so a large object of short keys cannot grow memory without limit. Two independent 64-bit hashes make a
        // false duplicate collision practically impossible.
        struct sax_key_fingerprint {
            std::uint64_t first;
            std::uint64_t second;
            bool operator==(const sax_key_fingerprint&) const = default;
        };

        struct sax_key_fingerprint_hash {
            std::size_t operator()(const sax_key_fingerprint& value) const noexcept {
                const std::uint64_t mixed = value.first
                    ^ (value.second + 0x9e3779b97f4a7c15ULL + (value.first << 6) + (value.first >> 2));
                return static_cast<std::size_t>(mixed);
            }
        };

        inline sax_key_fingerprint fingerprint_key(const std::string_view key) noexcept {
            std::uint64_t first = 0xcbf29ce484222325ULL;
            std::uint64_t second = 0x84222325cbf29ce4ULL;
            for (const unsigned char c : key) {
                first ^= c;
                first *= 0x100000001b3ULL;
                second ^= static_cast<std::uint64_t>(c) + 0x9e3779b97f4a7c15ULL;
                second *= 0x100000001b3ULL;
                second ^= second >> 29;
            }
            first += 0x9e3779b97f4a7c15ULL;
            first = (first ^ (first >> 30)) * 0xbf58476d1ce4e5b9ULL;
            first = (first ^ (first >> 27)) * 0x94d049bb133111ebULL;
            first ^= first >> 31;
            second += 0x9e3779b97f4a7c15ULL;
            second = (second ^ (second >> 30)) * 0xbf58476d1ce4e5b9ULL;
            second = (second ^ (second >> 27)) * 0x94d049bb133111ebULL;
            second ^= second >> 31;
            return {first, second};
        }

        class sax_parser {
        public:
            sax_parser(std::istream& stream, const parse_options& options, sax_handler& handler)
                : source_(stream, options.max_document_size), options_(options), handler_(handler) {}
            sax_parser(const std::string_view text, const parse_options& options, sax_handler& handler)
                : source_(text, options.max_document_size), options_(options), handler_(handler) {}

            void parse_document() {
                skip_ws();
                parse_value();
                skip_ws();
                if (source_.peek() >= 0) fail("Text after the end of the JSON.");
            }

        private:
            sax_source source_;
            parse_options options_;
            sax_handler& handler_;
            std::size_t depth_ {0};
            std::size_t values_ {0};
            std::vector<std::unordered_set<sax_key_fingerprint, sax_key_fingerprint_hash>> object_keys_;

            [[noreturn]] void fail(const std::string_view reason) const {
                const auto at = source_.where();
                throw error_parsing(reason, at.line, at.column, at.offset);
            }

            [[noreturn]] void fail_at(const std::string_view reason, const sax_position& at) const {
                throw error_parsing(reason, at.line, at.column, at.offset);
            }

            [[nodiscard]] bool at_char(const char c) { return source_.peek() == static_cast<unsigned char>(c); }

            void skip_ws() {
                while (true) {
                    const int c = source_.peek();
                    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                        (void) source_.get();
                        continue;
                    }
                    if (!options_.allow_comments || c != '/') return;
                    const auto comment = source_.where();
                    (void) source_.get();
                    const int kind = source_.peek();
                    if (kind < 0) fail_at("A comment is not closed.", comment);
                    if (kind == '/') {
                        (void) source_.get();
                        while (true) {
                            const int ch = source_.peek();
                            if (ch < 0 || ch == '\n') break;
                            (void) source_.get();
                        }
                        continue;
                    }
                    if (kind != '*') fail("Invalid comment.");
                    (void) source_.get();
                    while (true) {
                        const int ch = source_.peek();
                        if (ch < 0) fail_at("A comment is not closed.", comment);
                        (void) source_.get();
                        if (ch == '*' && source_.peek() == '/') {
                            (void) source_.get();
                            break;
                        }
                    }
                }
            }

            void expect_word(const std::string_view word) {
                const auto at = source_.where();
                for (const char expected : word) {
                    const int c = source_.get();
                    if (c < 0 || c != static_cast<unsigned char>(expected)) fail_at("Invalid literal.", at);
                }
            }

            void enter() {
                if (++depth_ > options_.max_depth) fail("Too deep nesting.");
            }

            void check_string_size(const std::size_t size, const sax_position& at) const {
                if (options_.max_string_size != 0 && size > options_.max_string_size)
                    fail_at("The string is longer than parse_options::max_string_size (" +
                        std::to_string(options_.max_string_size) + ").", at);
            }

            void count_value() {
                if (options_.max_size != 0 && ++values_ > options_.max_size)
                    fail("Too many values: the limit of parse_options::max_size is " + std::to_string(options_.max_size) + ".");
            }

            [[nodiscard]] std::optional<std::uint32_t> read_hex4() {
                std::uint32_t code = 0;
                for (int i = 0; i < 4; ++i) {
                    const int c = source_.get();
                    if (c < 0) return std::nullopt;
                    code <<= 4;
                    if (c >= '0' && c <= '9') code |= static_cast<std::uint32_t>(c - '0');
                    else if (c >= 'a' && c <= 'f') code |= static_cast<std::uint32_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') code |= static_cast<std::uint32_t>(c - 'A' + 10);
                    else return std::nullopt;
                }
                return code;
            }

            std::string read_string() {
                if (!at_char('"')) fail("A string is expected.");
                (void) source_.get();
                const auto content = source_.where();
                std::string result;
                while (true) {
                    const auto at = source_.where();
                    const int ch = source_.get();
                    if (ch < 0) fail("The string is not closed.");
                    const char c = static_cast<char>(ch);
                    if (c == '"') return result;
                    if (static_cast<unsigned char>(c) < 0x20) fail_at("A control character in a string must be escaped.", at);
                    if (c != '\\') {
                        if (ch < 0x80) {
                            result.push_back(c);
                            check_string_size(result.size(), content);
                            continue;
                        }
                        const auto need = (ch & 0xE0) == 0xC0 ? 2u : (ch & 0xF0) == 0xE0 ? 3u : (ch & 0xF8) == 0xF0 ? 4u : 0u;
                        if (need == 0) fail_at("Invalid UTF-8.", at);
                        char bytes[4];
                        bytes[0] = c;
                        for (std::size_t i = 1; i < need; ++i) {
                            const int next = source_.get();
                            if (next < 0) fail("The string is not closed.");
                            bytes[i] = static_cast<char>(next);
                        }
                        if (detail::utf8_length(std::string_view(bytes, need), 0) != need) fail_at("Invalid UTF-8.", at);
                        result.append(bytes, need);
                        check_string_size(result.size(), content);
                        continue;
                    }

                    const auto escape = at;
                    const int kind = source_.get();
                    if (kind < 0) fail_at("The string is not closed.", escape);
                    switch (static_cast<char>(kind)) {
                        case '"': result.push_back('"'); break;
                        case '\\': result.push_back('\\'); break;
                        case '/': result.push_back('/'); break;
                        case 'b': result.push_back('\b'); break;
                        case 'f': result.push_back('\f'); break;
                        case 'n': result.push_back('\n'); break;
                        case 'r': result.push_back('\r'); break;
                        case 't': result.push_back('\t'); break;
                        case 'u': {
                            auto code = read_hex4();
                            if (!code) fail_at("Invalid \\u escape.", escape);
                            if (*code >= 0xD800 && *code <= 0xDBFF) {
                                if (source_.get() != '\\' || source_.get() != 'u') fail_at("A lone surrogate.", escape);
                                const auto low = read_hex4();
                                if (!low || *low < 0xDC00 || *low > 0xDFFF) fail_at("A lone surrogate.", escape);
                                *code = 0x10000 + ((*code - 0xD800) << 10) + (*low - 0xDC00);
                            } else if (*code >= 0xDC00 && *code <= 0xDFFF)
                                fail_at("A lone surrogate.", escape);
                            detail::append_utf8(result, *code);
                            break;
                        }
                        default: fail_at("Invalid escape.", escape);
                    }
                    check_string_size(result.size(), content);
                }
            }

            std::string read_number() {
                const auto start = source_.where();
                std::string text;
                const auto take = [&]() {
                    const int c = source_.get();
                    if (c < 0) return;
                    text.push_back(static_cast<char>(c));
                    check_string_size(text.size(), start);
                };
                const auto digit = [this]() {
                    const int c = source_.peek();
                    return c >= '0' && c <= '9';
                };
                if (source_.peek() == '-') take();
                if (!digit()) fail_at("A value is expected.", start);
                if (source_.peek() == '0') take();
                else while (digit()) take();
                if (source_.peek() == '.') {
                    take();
                    if (!digit()) fail("A digit is expected after '.'.");
                    while (digit()) take();
                }
                if (const int c = source_.peek(); c == 'e' || c == 'E') {
                    take();
                    if (const int sign = source_.peek(); sign == '+' || sign == '-') take();
                    if (!digit()) fail("A digit is expected in the exponent.");
                    while (digit()) take();
                }
                return text;
            }

            void parse_array() {
                (void) source_.get();      // '['
                enter();
                handler_.on_array_begin();
                skip_ws();
                if (at_char(']')) {
                    (void) source_.get();
                    --depth_;
                    handler_.on_array_end();
                    return;
                }
                while (true) {
                    skip_ws();
                    parse_value();
                    skip_ws();
                    if (at_char(',')) {
                        const auto comma = source_.where();
                        (void) source_.get();
                        skip_ws();
                        if (options_.allow_trailing_commas && at_char(']')) break;
                        if (at_char(']')) fail_at("A value is expected after ',' (allow_trailing_commas is off).", comma);
                        continue;
                    }
                    if (at_char(']')) break;
                    fail("',' or ']' is expected.");
                }
                (void) source_.get();
                --depth_;
                handler_.on_array_end();
            }

            void parse_object() {
                (void) source_.get();      // '{'
                enter();
                handler_.on_object_begin();
                if (options_.duplicate_key == duplicate_keys::error) object_keys_.emplace_back();
                skip_ws();
                if (at_char('}')) {
                    (void) source_.get();
                    if (!object_keys_.empty()) object_keys_.pop_back();
                    --depth_;
                    handler_.on_object_end();
                    return;
                }
                while (true) {
                    skip_ws();
                    if (!at_char('"')) fail("A key is expected.");
                    const auto key_at = source_.where();
                    auto key = read_string();
                    if (options_.duplicate_key == duplicate_keys::error) {
                        count_value();      // a key is charged to max_size: the parser keeps it for duplicate detection
                        if (!object_keys_.back().insert(fingerprint_key(key)).second)
                            fail_at("A repeated key: \"" + key + "\".", key_at);
                    }
                    skip_ws();
                    if (!at_char(':')) fail("':' is expected.");
                    (void) source_.get();
                    skip_ws();
                    handler_.on_key(key);
                    parse_value();
                    skip_ws();
                    if (at_char(',')) {
                        const auto comma = source_.where();
                        (void) source_.get();
                        skip_ws();
                        if (options_.allow_trailing_commas && at_char('}')) break;
                        if (at_char('}')) fail_at("A key is expected after ',' (allow_trailing_commas is off).", comma);
                        continue;
                    }
                    if (at_char('}')) break;
                    fail("',' or '}' is expected.");
                }
                (void) source_.get();
                if (!object_keys_.empty()) object_keys_.pop_back();
                --depth_;
                handler_.on_object_end();
            }

            void parse_value() {
                if (source_.peek() < 0) fail("A value is expected.");
                count_value();
                const int c = source_.peek();
                switch (c) {
                    case 'n': expect_word("null"); handler_.on_null(); return;
                    case 't': expect_word("true"); handler_.on_boolean(true); return;
                    case 'f': expect_word("false"); handler_.on_boolean(false); return;
                    case '"': {
                        const auto text = read_string();
                        handler_.on_string(text);
                        return;
                    }
                    case '[': parse_array(); return;
                    case '{': parse_object(); return;
                    default: {
                        const auto text = read_number();
                        handler_.on_number(text);
                        return;
                    }
                }
            }
        };
    }

    inline void parse_sax(std::istream& stream, sax_handler& handler, const parse_options& options = {}) {
        detail::sax_parser(stream, options, handler).parse_document();
    }

    inline void parse_sax(const std::string_view source, sax_handler& handler, const parse_options& options = {}) {
        detail::sax_parser(source, options, handler).parse_document();
    }
}

#endif //ASHPRENGER_JSON_SAX_HPP