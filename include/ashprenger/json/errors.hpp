// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Error hierarchy of the JSON library: error and its type, parsing, key and index subclasses.

#ifndef ASHPRENGER_ERRORS_HPP
#define ASHPRENGER_ERRORS_HPP

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ashprenger::json {
    // The one family of the errors of the library: catching json::error catches everything below
    class error : public std::runtime_error {
    public:
        using std::runtime_error::runtime_error;
    };

    // A value of another type than the caller wants. The text names the expected and the actual type and, when it is
    // known, the path of the value: "Expected: integer, got: string (at \"smtp.port\")."
    class error_type : public error {
        static constexpr std::string_view const_str_message = "Invalid type.";
        std::string path_;
    public:
        explicit error_type(const std::string_view str = const_str_message) : error(std::string(str)) {}

        error_type(const std::string_view expected, const std::string_view actual, std::string path = {})
            : error(make_message(expected, actual, path)), path_(std::move(path)) {}

        // The path of the value, "" if the error is not about one ("smtp.port", "tags[2]")
        [[nodiscard]] const std::string& path() const noexcept { return path_; }

    private:
        static std::string make_message(const std::string_view expected, const std::string_view actual, const std::string_view path) {
            std::string result("Expected: ");
            result.append(expected).append(", got: ").append(actual).append(".");
            if (!path.empty()) result.append(" (at \"").append(path).append("\")");
            return result;
        }
    };

    // The text is not JSON. line and column (from 1, the column counts bytes) and offset (from 0) tell where the
    // parser has stopped; what() says it in words: "Parsing error at line 3, column 7: ',' or '}' expected."
    class error_parsing : public error {
        static constexpr std::string_view const_str_message = "Parsing error. Invalid JSON.";
        std::size_t line_ {0};
        std::size_t column_ {0};
        std::size_t offset_ {0};
    public:
        explicit error_parsing(const std::string_view str = const_str_message) : error(std::string(str)) {}
        error_parsing(const std::string_view reason, const std::size_t line, const std::size_t column, const std::size_t offset)
            : error("Parsing error at line " + std::to_string(line) + ", column " + std::to_string(column) + ": " + std::string(reason)),
            line_(line), column_(column), offset_(offset) {}

        [[nodiscard]] std::size_t line() const noexcept { return line_; }
        [[nodiscard]] std::size_t column() const noexcept { return column_; }
        [[nodiscard]] std::size_t offset() const noexcept { return offset_; }
    };

    // There is no such key: what() is "Key not found: <key> (at \"a.b\")" or the text that was given
    class error_no_key : public error {
        static constexpr std::string_view const_str_message = "Key not found.";
        std::string key_;
        std::string path_;
    public:
        explicit error_no_key(const std::string_view str = const_str_message) : error(std::string(str)) {}

        error_no_key(std::string key, std::string path)
            : error(make_message(key, path)), key_(std::move(key)), path_(std::move(path)) {}

        [[nodiscard]] const std::string& key() const noexcept { return key_; }
        [[nodiscard]] const std::string& path() const noexcept { return path_; }

    protected:
        // The message as the caller has written it (used by error_index, whose text is not about a key)
        struct raw_message {};
        error_no_key(const raw_message, std::string message, std::string path)
            : error(std::move(message)), path_(std::move(path)) {}

    private:
        static std::string make_message(const std::string_view key, const std::string_view path) {
            std::string result("Key not found: ");
            result.append(key);
            if (!path.empty()) result.append(" (at \"").append(path).append("\")");
            return result;
        }
    };

    // An index outside of an array. Derives from error_no_key, so a caller that catches "not found" catches it too;
    // what() is "index 3 of an array of 2".
    class error_index : public error_no_key {
        std::size_t index_ {0};
        std::size_t size_ {0};
    public:
        error_index(const std::size_t index, const std::size_t size, std::string path = {})
            : error_no_key(raw_message {}, make_message(index, size, path), std::move(path)), index_(index), size_(size) {}

        [[nodiscard]] std::size_t index() const noexcept { return index_; }
        [[nodiscard]] std::size_t size() const noexcept { return size_; }

    private:
        static std::string make_message(const std::size_t index, const std::size_t size, const std::string_view path) {
            std::string result("index " + std::to_string(index) + " of an array of " + std::to_string(size));
            if (!path.empty()) result.append(" (at \"").append(path).append("\")");
            return result;
        }
    };
}
#endif //ASHPRENGER_ERRORS_HPP