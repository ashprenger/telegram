// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// JSON value: storage, conversions, paths, JSON Pointer, Merge Patch and block helpers.

#ifndef ASHPRENGER_VALUE_HPP
#define ASHPRENGER_VALUE_HPP

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "errors.hpp"

namespace ashprenger::json {
    class value;
    class object;

    using array = std::vector<value>;

    // The order of the keys of an object in the text: sorted gives the same text every time (logs, tests),
    // unordered is the order of the hash table (faster), insertion is the order the keys were added in
    enum class key_order { sorted, unordered, insertion };

    // A key that is met twice in one object: the last one wins (the usual behaviour), the first one wins, or the
    // text is refused
    enum class duplicate_keys { last, first, error };

    // A number that was kept as its original text (J14): an integer that does not fit into 64 bits is not turned
    // into a double when parse_options::keep_number_text is on
    struct raw_number {
        std::string text;
        bool operator==(const raw_number&) const = default;
    };

    // The names of the values of an enum (J18): specialize it for an enum and give it a static constexpr array of
    // std::pair<E, std::string_view> named entries
    template <typename E>
    struct enum_names {};

    struct parse_options {
        // Arrays and objects nested deeper than this are an error (the parser is recursive: "[[[[..." must not
        // overflow the stack)
        std::size_t max_depth {512};
        // The number of the values of the document, the length of one string and the length of the whole text in
        // bytes; 0 is "no limit"
        std::size_t max_size {0};
        std::size_t max_string_size {0};
        std::size_t max_document_size {0};
        // // and /* */ comments outside of the strings
        bool allow_comments {false};
        // [1, 2,] and {"a": 1,}
        bool allow_trailing_commas {false};
        duplicate_keys duplicate_key {duplicate_keys::last};
        // J14: keep the text of an integer that does not fit into 64 bits instead of turning it into a double
        bool keep_number_text {false};

        // J17: the limits for a text from an untrusted side (a network peer, a mailbox): 16 MiB of text, 16M values,
        // a string of 1 MiB, a nesting of 64 and no repeated keys
        static parse_options untrusted() {
            parse_options options;
            options.max_depth = 64;
            options.max_size = 16u * 1024u * 1024u;
            options.max_string_size = 1024u * 1024u;
            options.max_document_size = 16u * 1024u * 1024u;
            options.duplicate_key = duplicate_keys::error;
            return options;
        }
    };

    // How dump() writes the text: indent 0 is one line, order is the order of the keys, ensure_ascii escapes every
    // character above 0x7F as \uXXXX (a text-safe JSON for a 7-bit channel)
    struct print_options {
        unsigned indent {0};
        key_order order {key_order::sorted};
        bool ensure_ascii {false};
    };

    namespace detail {
        // The length of the UTF-8 character at text[pos] (RFC 3629: no overlong forms, no surrogates, not above
        // U+10FFFF), 0 if it is not valid
        inline std::size_t utf8_length(const std::string_view text, const std::size_t pos) {
            const auto at = [&](const std::size_t i) { return static_cast<unsigned char>(text[i]); };
            const unsigned c = at(pos);
            const auto continuation = [&](const std::size_t i, const unsigned low = 0x80, const unsigned high = 0xBF) {
                return pos + i < text.size() && at(pos + i) >= low && at(pos + i) <= high;
            };
            if (c < 0x80) return 1;
            if (c >= 0xC2 && c <= 0xDF) return continuation(1) ? 2 : 0;
            if (c == 0xE0) return continuation(1, 0xA0) && continuation(2) ? 3 : 0;
            if (c == 0xED) return continuation(1, 0x80, 0x9F) && continuation(2) ? 3 : 0;
            if (c >= 0xE1 && c <= 0xEF) return continuation(1) && continuation(2) ? 3 : 0;
            if (c == 0xF0) return continuation(1, 0x90) && continuation(2) && continuation(3) ? 4 : 0;
            if (c >= 0xF1 && c <= 0xF3) return continuation(1) && continuation(2) && continuation(3) ? 4 : 0;
            if (c == 0xF4) return continuation(1, 0x80, 0x8F) && continuation(2) && continuation(3) ? 4 : 0;
            return 0;
        }

        // The code point of a UTF-8 character whose length utf8_length() has returned
        inline std::uint32_t utf8_code_point(const std::string_view text, const std::size_t pos, const std::size_t length) {
            const auto byte = [&](const std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(text[pos + i])); };
            switch (length) {
                case 1: return byte(0);
                case 2: return ((byte(0) & 0x1F) << 6) | (byte(1) & 0x3F);
                case 3: return ((byte(0) & 0x0F) << 12) | ((byte(1) & 0x3F) << 6) | (byte(2) & 0x3F);
                default: return ((byte(0) & 0x07) << 18) | ((byte(1) & 0x3F) << 12) | ((byte(2) & 0x3F) << 6) | (byte(3) & 0x3F);
            }
        }
    }

    // Escapes a string for JSON output: quotes, backslashes and control characters; with ensure_ascii every character
    // above 0x7F becomes \uXXXX (a surrogate pair above U+FFFF)
    inline std::string escape_string(const std::string_view text, const bool ensure_ascii = false) {
        static constexpr char hex[] = "0123456789abcdef";
        std::string result;
        result.reserve(text.size());
        const auto unicode = [&result](const std::uint32_t code) {
            const auto unit = [&result](const std::uint32_t value) {
                result.append("\\u");
                result.push_back(hex[(value >> 12) & 0x0F]);
                result.push_back(hex[(value >> 8) & 0x0F]);
                result.push_back(hex[(value >> 4) & 0x0F]);
                result.push_back(hex[value & 0x0F]);
            };
            if (code > 0xFFFF) {
                unit(0xD800 + ((code - 0x10000) >> 10));
                unit(0xDC00 + ((code - 0x10000) & 0x3FF));
            } else
                unit(code);
        };
        for (std::size_t i = 0; i < text.size();) {
            const char c = text[i];
            switch (c) {
                case '"': result.append("\\\""); ++i; break;
                case '\\': result.append("\\\\"); ++i; break;
                case '\b': result.append("\\b"); ++i; break;
                case '\f': result.append("\\f"); ++i; break;
                case '\n': result.append("\\n"); ++i; break;
                case '\r': result.append("\\r"); ++i; break;
                case '\t': result.append("\\t"); ++i; break;
                default:
                    if (static_cast<unsigned char>(c) < 0x20) {
                        result.append("\\u00");
                        result.push_back(hex[static_cast<unsigned char>(c) >> 4]);
                        result.push_back(hex[static_cast<unsigned char>(c) & 0x0f]);
                        ++i;
                    } else if (ensure_ascii && static_cast<unsigned char>(c) >= 0x80) {
                        const auto length = detail::utf8_length(text, i);
                        if (length == 0) {
                            // Not UTF-8: escape the byte itself as \u00XX so the output stays 7-bit
                            unicode(static_cast<unsigned char>(c));
                            ++i;
                        } else {
                            unicode(detail::utf8_code_point(text, i, length));
                            i += length;
                        }
                    } else {
                        result.push_back(c);
                        ++i;
                    }
            }
        }
        return result;
    }

    namespace detail {
        template <typename T>
        concept json_integer = std::is_integral_v<T> && !std::is_same_v<T, bool>;

        template <typename>
        inline constexpr bool always_false = false;

        template <typename T>
        concept string_like = std::is_convertible_v<const T&, std::string_view>;

        // The types that have their own constructors of value: a container of them is not taken as a container
        template <typename R>
        concept json_own_type = std::same_as<std::remove_cvref_t<R>, value> || std::same_as<std::remove_cvref_t<R>, object>
            || std::same_as<std::remove_cvref_t<R>, array> || string_like<std::remove_cvref_t<R>>;

        template <typename R>
        concept has_mapped_type = requires { typename std::remove_cvref_t<R>::key_type; typename std::remove_cvref_t<R>::mapped_type; };

        // The key types that key_from can turn from a JSON name into a map key: an owning string type or an integer
        template <typename K>
        concept readable_key = json_integer<K> || std::same_as<std::remove_cvref_t<K>, std::string>
            || (string_like<K> && !std::same_as<std::remove_cvref_t<K>, std::string_view>
                && !std::is_pointer_v<std::remove_cvref_t<K>>
                && std::constructible_from<std::remove_cvref_t<K>, std::string_view>);

        // A map whose keys cannot be stored (std::string_view would dangle with the json::object, a pointer key is
        // not constructible from a name)
        template <typename T>
        concept unsupported_map_key = requires {
            typename std::remove_cvref_t<T>::key_type;
            typename std::remove_cvref_t<T>::mapped_type;
            requires (!readable_key<typename std::remove_cvref_t<T>::key_type>);
        };

        // The key of a JSON object: a text, or an integer that is written in decimal
        template <typename K>
        concept json_key = string_like<K> || json_integer<K>;

        // A container of keys and values (std::map, std::unordered_map ...) with text or integer keys: an object
        template <typename R>
        concept json_map = !json_own_type<R> && std::ranges::input_range<R> && has_mapped_type<R>
            && json_key<typename std::remove_cvref_t<R>::key_type>
            && std::is_constructible_v<value, typename std::remove_cvref_t<R>::mapped_type>;

        // Any other container (std::vector, std::list, std::set, std::array, C array ...) of values: an array
        template <typename R>
        concept json_sequence = !json_own_type<R> && std::ranges::input_range<R> && !has_mapped_type<R>
            && std::is_constructible_v<value, std::ranges::range_value_t<R>>;

        template <typename K>
        std::string key_text(const K& key) {
            if constexpr (json_integer<K>) return std::to_string(key);
            else return std::string(std::string_view(key));
        }

        // ---------------------------------------------------------------- reading a value back into a container
        // A range of elements that a value can be converted to: std::vector, std::list, std::set, std::array ...
        template <typename T>
        concept readable_sequence = std::ranges::input_range<T> && !string_like<T> && !has_mapped_type<T>
            && !std::same_as<std::remove_cvref_t<T>, value> && !std::same_as<std::remove_cvref_t<T>, object>;

        // std::map, std::unordered_map ... of keys and values
        template <typename T>
        concept readable_map = std::ranges::input_range<T> && has_mapped_type<T>
            && !std::same_as<std::remove_cvref_t<T>, object> && !unsupported_map_key<T>;

        template <typename T> struct optional_like : std::false_type {};
        template <typename T> struct optional_like<std::optional<T>> : std::true_type { using element = T; };

        template <typename T> struct pair_like : std::false_type {};
        template <typename A, typename B> struct pair_like<std::pair<A, B>> : std::true_type {
            using first = A;
            using second = B;
        };

        template <typename T> struct tuple_like : std::false_type {};
        template <typename... A> struct tuple_like<std::tuple<A...>> : std::true_type {
            static constexpr std::size_t size = sizeof...(A);
        };

        template <typename T> struct std_array_traits : std::false_type {};
        template <typename E, std::size_t N> struct std_array_traits<std::array<E, N>> : std::true_type {
            using element = E;
            static constexpr std::size_t size = N;
        };

        // The key of a std::map/std::unordered_map from the name in the JSON object
        template <typename K>
        K key_from(const std::string_view key) {
            if constexpr (std::same_as<std::remove_cvref_t<K>, std::string_view>) {
                static_assert(always_false<K>,
                    "as<T>: a map with std::string_view keys is not supported: the keys would dangle when the value is gone; use std::string");
            } else if constexpr (std::is_same_v<K, std::string>) return std::string(key);
            else if constexpr (string_like<K>) return K(key);
            else {
                K result {};
                const auto [ptr, ec] = std::from_chars(key.data(), key.data() + key.size(), result);
                if (ec != std::errc {} || ptr != key.data() + key.size())
                    throw error_type("an integer key", "\"" + std::string(key) + "\"");
                return result;
            }
        }

        template <typename K>
        bool key_readable(const std::string_view key) {
            if constexpr (std::is_same_v<K, std::string> || string_like<K>) {
                (void) key;
                return true;
            } else {
                K result {};
                const auto [ptr, ec] = std::from_chars(key.data(), key.data() + key.size(), result);
                return ec == std::errc {} && ptr == key.data() + key.size();
            }
        }

        // J18: an enum with a json::enum_names specialization

        // J18: an enum with a json::enum_names specialization
        template <typename E>
        concept named_enum = std::is_enum_v<E> && requires { enum_names<E>::entries; };

        template <typename E>
        std::string_view enum_name_of(const E value) {
            if constexpr (named_enum<E>) {
                for (const auto& entry : enum_names<E>::entries)
                    if (entry.first == value) return std::string_view(entry.second);
            }
            return {};
        }

        template <typename E>
        std::optional<E> enum_from_name(const std::string_view name) {
            if constexpr (named_enum<E>) {
                for (const auto& entry : enum_names<E>::entries)
                    if (std::string_view(entry.second) == name) return entry.first;
            }
            return std::nullopt;
        }

        // J18: std::chrono::time_point of the system clock <-> ISO 8601 in UTC ("2026-12-14T10:20:30Z")
        template <typename T>
        concept sys_time_point = requires { typename T::clock; typename T::duration; }
            && std::same_as<typename T::clock, std::chrono::system_clock>;

        inline long long days_from_civil(const int y, const unsigned m, const unsigned d) noexcept {
            const long long year = y - (m <= 2 ? 1 : 0);
            const long long era = (year >= 0 ? year : year - 399) / 400;
            const unsigned yoe = static_cast<unsigned>(year - era * 400);
            const unsigned doy = static_cast<unsigned>(
                (153 * (static_cast<int>(m) + (m > 2 ? -3 : 9)) + 2) / 5 + static_cast<int>(d) - 1);
            const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
            return era * 146097 + static_cast<long long>(doe) - 719468;
        }

        inline void civil_from_days(const long long z, int& y, unsigned& m, unsigned& d) noexcept {
            const long long shifted = z + 719468;
            const long long era = (shifted >= 0 ? shifted : shifted - 146096) / 146097;
            const unsigned doe = static_cast<unsigned>(shifted - era * 146097);
            const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
            const long long year = static_cast<long long>(yoe) + era * 400;
            const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
            const unsigned mp = (5 * doy + 2) / 153;
            d = doy - (153 * mp + 2) / 5 + 1;
            m = mp < 10 ? mp + 3 : mp - 9;
            y = static_cast<int>(year + (m <= 2 ? 1 : 0));
        }

        template <typename T>
        std::string format_iso8601(const T value) {
            using namespace std::chrono;
            const auto tp = system_clock::time_point(duration_cast<system_clock::duration>(value.time_since_epoch()));
            const auto whole = floor<seconds>(tp);
            const auto sub = duration_cast<nanoseconds>(tp - whole).count();
            const auto day_count = floor<days>(whole.time_since_epoch()).count();
            int year = 0;
            unsigned month = 0, day = 0;
            civil_from_days(day_count, year, month, day);
            if (year < 0 || year > 9999)
                throw error_type("a year from 0000 to 9999", std::to_string(year));
            const auto of_day = duration_cast<seconds>(whole.time_since_epoch()).count() - day_count * 86400LL;
            const auto hour = of_day / 3600;
            const auto minute = (of_day % 3600) / 60;
            const auto second = of_day % 60;
            char buffer[64];
            const int length = std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02uT%02lld:%02lld:%02lld",
                year, month, day, static_cast<long long>(hour), static_cast<long long>(minute), static_cast<long long>(second));
            std::string result(buffer, static_cast<std::size_t>(length));
            if (sub != 0) {
                char fraction[16];
                const int count = std::snprintf(fraction, sizeof(fraction), "%09lld", static_cast<long long>(sub));
                std::string_view digits(fraction, static_cast<std::size_t>(count));
                while (!digits.empty() && digits.back() == '0') digits.remove_suffix(1);
                result.push_back('.');
                result.append(digits);
            }
            result.push_back('Z');
            return result;
        }

        struct iso8601_time {
            long long seconds;
            long long nanoseconds;
        };

        inline bool number_text_is_underflow(const std::string_view text) noexcept {
            std::size_t i = 0;
            if (i < text.size() && (text[i] == '-' || text[i] == '+')) ++i;
            long long integer_digits = 0;
            long long digit_index = 0;
            long long first_nonzero = -1;
            bool fraction = false;
            for (; i < text.size(); ++i) {
                const char c = text[i];
                if (c == 'e' || c == 'E') break;
                if (c == '.') {
                    fraction = true;
                    continue;
                }
                if (c < '0' || c > '9') break;
                if (!fraction) ++integer_digits;
                if (c != '0' && first_nonzero < 0) first_nonzero = digit_index;
                ++digit_index;
            }
            if (first_nonzero < 0) return true;
            const long long place = first_nonzero < integer_digits
                ? integer_digits - 1 - first_nonzero
                : -(first_nonzero - integer_digits + 1);
            long long exponent = 0;
            if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
                ++i;
                bool negative = false;
                if (i < text.size() && (text[i] == '+' || text[i] == '-')) {
                    negative = text[i] == '-';
                    ++i;
                }
                long long value = 0;
                for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i)
                    if (value < 1000000000LL) value = value * 10 + (text[i] - '0');
                exponent = negative ? -value : value;
            }
            return exponent + place < 0;
        }

        inline std::optional<iso8601_time> parse_iso8601(const std::string_view text) {
            const auto digits = [&text](const std::size_t pos, const std::size_t count, int& out) {
                if (pos + count > text.size()) return false;
                int result = 0;
                for (std::size_t i = 0; i < count; ++i) {
                    const char c = text[pos + i];
                    if (c < '0' || c > '9') return false;
                    result = result * 10 + (c - '0');
                }
                out = result;
                return true;
            };
            if (text.size() < 19) return std::nullopt;
            int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
            if (!digits(0, 4, year) || text[4] != '-' || !digits(5, 2, month) || text[7] != '-' || !digits(8, 2, day)) return std::nullopt;
            if (text[10] != 'T' && text[10] != 't' && text[10] != ' ') return std::nullopt;
            if (!digits(11, 2, hour) || text[13] != ':' || !digits(14, 2, minute) || text[16] != ':' || !digits(17, 2, second)) return std::nullopt;
            if (month < 1 || month > 12 || day < 1 || hour > 23 || minute > 59 || second > 59) return std::nullopt;
            const auto leap_year = [](const int y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); };
            static constexpr int days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            const int max_day = days_in_month[month - 1] + (month == 2 && leap_year(year) ? 1 : 0);
            if (day > max_day) return std::nullopt;
            std::size_t pos = 19;
            long long nanos = 0;
            if (pos < text.size() && text[pos] == '.') {
                ++pos;
                const auto start = pos;
                while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
                const auto count = pos - start;
                if (count == 0) return std::nullopt;
                long long value = 0;
                for (std::size_t i = 0; i < count && i < 9; ++i) value = value * 10 + (text[start + i] - '0');
                for (std::size_t i = count; i < 9; ++i) value *= 10;
                nanos = value;
            }
            long long offset = 0;
            if (pos < text.size()) {
                if (text[pos] == 'Z' || text[pos] == 'z') ++pos;
                else if (text[pos] == '+' || text[pos] == '-') {
                    const char sign = text[pos++];
                    int offset_hour = 0, offset_minute = 0;
                    if (!digits(pos, 2, offset_hour)) return std::nullopt;
                    pos += 2;
                    if (pos < text.size() && text[pos] == ':') ++pos;
                    if (!digits(pos, 2, offset_minute)) return std::nullopt;
                    pos += 2;
                    if (offset_hour > 23 || offset_minute > 59) return std::nullopt;
                    offset = (offset_hour * 3600LL + offset_minute * 60LL) * (sign == '+' ? 1 : -1);
                } else return std::nullopt;
            }
            if (pos != text.size()) return std::nullopt;
            const long long total_seconds = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day)) * 86400LL
                + hour * 3600LL + minute * 60LL + second - offset;
            return iso8601_time {total_seconds, nanos};
        }

        template <typename Duration>
        std::optional<Duration> iso8601_duration(const iso8601_time& time) {
            using rep = typename Duration::rep;
            constexpr long long num = static_cast<long long>(Duration::period::num);
            constexpr long long den = static_cast<long long>(Duration::period::den);
            if constexpr (std::is_integral_v<rep>) {
                if constexpr (den % num == 0) {
                    constexpr long long ticks_per_second = den / num;
                    const long double total = (static_cast<long double>(time.seconds)
                        + static_cast<long double>(time.nanoseconds) / 1000000000.0L) * static_cast<long double>(ticks_per_second);
                    const long double margin = static_cast<long double>(ticks_per_second) * 2.0L + 2.0L;
                    if (!(total >= static_cast<long double>(std::numeric_limits<rep>::min()) + margin
                          && total <= static_cast<long double>(std::numeric_limits<rep>::max()) - margin))
                        return std::nullopt;
                    const long long whole = time.seconds * ticks_per_second;
                    long long fraction = 0;
                    bool remainder = false;
                    if (time.nanoseconds != 0) {
                        if (ticks_per_second <= 4000000000LL) {
                            const long long product = time.nanoseconds * ticks_per_second;
                            fraction = product / 1000000000LL;
                            remainder = product % 1000000000LL != 0;
                        } else {
                            const long double scaled = static_cast<long double>(time.nanoseconds)
                                * static_cast<long double>(ticks_per_second) / 1000000000.0L;
                            fraction = static_cast<long long>(scaled);
                            remainder = scaled != static_cast<long double>(fraction);
                        }
                    }
                    long long ticks = whole + fraction;
                    if (time.seconds < 0 && time.nanoseconds > 0 && remainder) ++ticks;
                    return Duration {static_cast<rep>(ticks)};
                } else {
                    const long double total_seconds = static_cast<long double>(time.seconds)
                        + static_cast<long double>(time.nanoseconds) / 1000000000.0L;
                    const long double ticks_per_second = static_cast<long double>(den) / static_cast<long double>(num);
                    const long double ticks_real = total_seconds * ticks_per_second;
                    const long double margin = ticks_per_second + 2.0L;
                    if (!(ticks_real >= static_cast<long double>(std::numeric_limits<rep>::min()) + margin
                          && ticks_real <= static_cast<long double>(std::numeric_limits<rep>::max()) - margin))
                        return std::nullopt;
                    const long double truncated = ticks_real < 0 ? -std::floor(-ticks_real) : std::floor(ticks_real);
                    return Duration {static_cast<rep>(truncated)};
                }
            } else {
                const long double total_seconds = static_cast<long double>(time.seconds)
                    + static_cast<long double>(time.nanoseconds) / 1000000000.0L;
                const long double ticks_per_second = static_cast<long double>(den) / static_cast<long double>(num);
                return Duration {static_cast<rep>(total_seconds * ticks_per_second)};
            }
        }

        template <typename T>
        std::optional<T> parse_iso8601_as(const std::string_view text) {
            const auto parsed = parse_iso8601(text);
            if (!parsed) return std::nullopt;
            const auto value = iso8601_duration<typename T::duration>(*parsed);
            if (!value) return std::nullopt;
            return T {*value};
        }

        // An element of an array into a container: push_back where it exists, insert into a std::set
        template <typename C, typename E>
        void push_element(C& container, E&& element) {
            if constexpr (requires { container.push_back(std::forward<E>(element)); })
                container.push_back(std::forward<E>(element));
            else
                container.insert(std::forward<E>(element));
        }

        // from_json(const value&, T&) found by ADL: a user structure
        template <typename T>
        concept json_readable = requires(const value& source, T& target) { from_json(source, target); };
    }

    // One JSON value. A value that holds an array works as a container of values (size, begin, push_back...), one
    // that holds an object gives its members by key (at, operator[], contains, get). Using a value as something it
    // does not hold throws error_type.
    class value {
    public:
        // The kind of the stored payload; type()/is_*() expose it without parsing.
        enum value_t {
            t_null,
            t_boolean,
            t_number,       // a negative integer (int64_t), or one made from a signed type
            t_u_number,     // a non-negative integer (uint64_t)
            t_floating,
            t_number_text,  // an integer that did not fit into 64 bits, kept as its text (J14)
            t_string,
            t_array,
            t_object
        };

        using size_type = std::size_t;
        using iterator = array::iterator;
        using const_iterator = array::const_iterator;

        // ---- construction, copy and move ----------------------------------------------------------------
        value() noexcept;
        value(std::nullptr_t) noexcept;
        value(value&& other) noexcept;
        value& operator=(value&& other) noexcept;
        value(const value& other);
        value& operator=(const value& other);
        ~value();

        value(bool v) noexcept;
        // Any integer type (int, long, size_t...): a signed one is kept as int64_t, an unsigned one as uint64_t
        template <detail::json_integer T> value(T v) noexcept;
        value(double v) noexcept;
        value(raw_number v);
        // J18: an enum with json::enum_names prints as its name, an enum without as its number
        template <typename E> requires std::is_enum_v<E>
        value(E v);
        // J18: an ISO 8601 time in UTC ("2026-12-14T10:20:30Z")
        template <typename T> requires detail::sys_time_point<T>
        value(T v);
        value(std::string v) noexcept;
        value(std::string_view v);
        value(const char* v);                   // without it a text literal would become a bool
        value(array v);
        value(std::unique_ptr<array> v) noexcept;
        value(std::unique_ptr<object> v) noexcept;
        value(const object& v);
        value(object&& v);
        // An array of the values
        value(std::initializer_list<value> init);
        // A container becomes an array of its elements: value(std::vector<int>{1, 2}) is [1,2], a std::set of
        // strings is an array of strings; containers in a container become arrays in an array
        template <detail::json_sequence R> value(R&& container);
        // A container of keys and values becomes an object: value(std::map<std::string, int>{{"a", 1}}) is {"a":1};
        // integer keys are written in decimal ({"1": ...}), the values are converted as above
        template <detail::json_map M> value(M&& map);

        // ---- type inspection (never throws) -------------------------------------------------------------
        [[nodiscard]] value_t type() const;
        [[nodiscard]] bool type(value_t t) const;

        [[nodiscard]] bool is_null() const;
        [[nodiscard]] bool is_boolean() const;
        [[nodiscard]] bool is_number() const;
        [[nodiscard]] bool is_u_number() const;
        [[nodiscard]] bool is_floating() const;
        [[nodiscard]] bool is_number_text() const;
        [[nodiscard]] bool is_string() const;
        [[nodiscard]] bool is_array() const;
        [[nodiscard]] bool is_object() const;

        // ---- typed accessors; a wrong stored type throws error_type -------------------------------------
        [[nodiscard]] bool as_bool() const;
        [[nodiscard]] std::int64_t as_int() const;
        [[nodiscard]] std::uint64_t as_uint() const;
        [[nodiscard]] double as_float() const;
        // The original text of a big integer kept with keep_number_text (J14)
        [[nodiscard]] std::string_view number_text() const;
        // The text of a string; the JSON text of anything else
        [[nodiscard]] std::string as_string(unsigned indent = 0, key_order order = key_order::sorted) const;
        // Always the JSON text, a string included (with its quotes)
        [[nodiscard]] std::string dump(const print_options& options = {}) const;
        [[nodiscard]] std::string dump(unsigned indent, key_order order = key_order::sorted, bool ensure_ascii = false) const;
        // The same, appended to text (the recursion does not build a string per level)
        void dump_to(std::string& out, const print_options& options = {}, unsigned level = 0) const;
        // The array or the object itself (not a copy); from a temporary value it is moved out
        [[nodiscard]] const array& as_array() const &;
        [[nodiscard]] array& as_array() &;
        [[nodiscard]] array as_array() &&;
        [[nodiscard]] const object& as_object() const &;
        [[nodiscard]] object& as_object() &;
        [[nodiscard]] object as_object() &&;

        // ---- generic conversions: as<T>()/is<T>()/holds<T>() (see the table in docs/json.md) ------------
        template <typename T> [[nodiscard]] T as_integral() const;
        template <typename T> [[nodiscard]] T as() const;
        template <typename T> [[nodiscard]] bool is() const;
        template <typename T> [[nodiscard]] bool holds() const;

        // ---- explicit conversion operators; a wrong type throws error_type ------------------------------
        explicit operator bool() const;
        explicit operator std::int64_t() const;
        explicit operator std::uint64_t() const;
        explicit operator double() const;
        explicit operator std::string() const;
        explicit operator object() const;

        // ---------------------------------------------------------------- array and object
        // The number of the elements of an array or of the members of an object
        [[nodiscard]] size_type size() const;
        [[nodiscard]] bool empty() const;
        void clear();

        // ---------------------------------------------------------------- array as a container
        [[nodiscard]] iterator begin();
        [[nodiscard]] iterator end();
        [[nodiscard]] const_iterator begin() const;
        [[nodiscard]] const_iterator end() const;
        [[nodiscard]] const_iterator cbegin() const;
        [[nodiscard]] const_iterator cend() const;

        [[nodiscard]] value& at(size_type index);
        [[nodiscard]] const value& at(size_type index) const;
        value& operator[](size_type index);
        const value& operator[](size_type index) const;
        [[nodiscard]] value& front();
        [[nodiscard]] const value& front() const;
        [[nodiscard]] value& back();
        [[nodiscard]] const value& back() const;

        void push_back(const value& v);
        void push_back(value&& v);
        template <typename... Args> value& emplace_back(Args&&... args);
        void pop_back();
        iterator insert(const_iterator pos, value v);
        iterator erase(const_iterator pos);
        void reserve(size_type count);

        // ---------------------------------------------------------------- object member access
        // error_no_key if there is no such member
        [[nodiscard]] value& at(std::string_view key);
        [[nodiscard]] const value& at(std::string_view key) const;
        // Adds a null member if there is none; a null value becomes an empty object first
        value& operator[](std::string_view key);
        const value& operator[](std::string_view key) const;
        [[nodiscard]] bool contains(std::string_view key) const;
        // nullptr if there is no such member (or the value is not an object)
        [[nodiscard]] const value* find(std::string_view key) const;
        [[nodiscard]] value* find(std::string_view key);
        // The member as T; the default if there is no member or it is null; error_type if it has another type
        template <typename T> [[nodiscard]] T get(std::string_view key, T default_value) const;
        // The element as T; the default if there is no such index
        template <typename T> [[nodiscard]] T get(size_type index, T default_value) const;
        // The member as T and a flag that is true only when the member exists but has another type (never throws)
        template <typename T> [[nodiscard]] std::pair<std::optional<T>, bool> try_get(std::string_view key) const;
        // The member as T; the default if there is no member; nothing if the member has another type than the default (never throws)
        template <typename T> [[nodiscard]] std::optional<T> try_get_or(std::string_view key, T default_value) const;
        template <typename T> [[nodiscard]] std::optional<T> try_at(size_type index) const;
        // as<T>() or the default: for a value that is not of the type, for null and for a missing path
        template <typename T> [[nodiscard]] T value_or(T default_value) const;
        template <typename T> [[nodiscard]] T value_or(std::string_view path, T default_value) const;
        // as<T>(), nothing instead of the exception
        template <typename T> [[nodiscard]] std::optional<T> try_as() const;

        // A path of keys and indexes: "a.b[2].c". error_no_key / error_type if a step does not exist;
        // find_path returns nullptr instead. Keys with '.' or '[' cannot be written in a path.
        [[nodiscard]] const value& at_path(std::string_view path) const;
        [[nodiscard]] const value* find_path(std::string_view path) const;
        [[nodiscard]] value& at_path(std::string_view path);
        [[nodiscard]] value* find_path(std::string_view path);
        // The value at the path; the intermediate steps must exist, the last one is created
        void set_path(std::string_view path, value v);
        // The same, but the missing intermediate objects are created ("a.b.c" makes "a" and "b")
        value& emplace_path(std::string_view path);
        template <typename... Args> value& emplace_path(std::string_view path, Args&&... args);

        // JSON Pointer (RFC 6901): "/a/b~1c/0" - '~1' is '/', '~0' is '~', so any key may be addressed
        [[nodiscard]] const value& at_pointer(std::string_view pointer) const;
        [[nodiscard]] const value* find_pointer(std::string_view pointer) const;

        // ---------------------------------------------------------------- building values
        // The object (or the array) itself; error_type for another type
        [[nodiscard]] const object& members() const;
        [[nodiscard]] object& members();
        [[nodiscard]] const array& items() const;
        [[nodiscard]] array& items();
        // Appends the values to an array (an empty value becomes an array first)
        value& push(const value& v);
        value& push(value&& v);
        template <typename T, typename... Args> value& push(T&& first, Args&&... rest);
        // JSON Merge Patch (RFC 7396): an object of the patch is merged member by member, a null removes, anything
        // else replaces the value
        void merge(const value& patch);

        // Deep comparison; an integer is equal to the same integer of the other kind (5 as int64_t and as uint64_t)
        bool operator==(const value& other) const;

        static value empty_array();
        static value empty_object();

    private:
        friend class object;
        using storage_t = std::variant<
            std::monostate,
            bool,
            std::int64_t,
            std::uint64_t,
            double,
            raw_number,
            std::string,
            std::unique_ptr<array>,
            std::unique_ptr<object>
        >;

        storage_t value_ {};
        value_t type_ { t_null };

        [[nodiscard]] array& array_ref() const;
        [[nodiscard]] object& object_ref() const;
        template <typename T, std::size_t... I> [[nodiscard]] T as_tuple(std::index_sequence<I...>) const;
        template <typename T, std::size_t... I> [[nodiscard]] bool tuple_is(std::index_sequence<I...>) const;
    };

    namespace detail {
        // The name of a type of value, for the messages of the errors
        inline std::string_view type_name(const value::value_t type) {
            switch (type) {
                case value::t_null: return "null";
                case value::t_boolean: return "boolean";
                case value::t_number: return "integer";
                case value::t_u_number: return "integer";
                case value::t_floating: return "number";
                case value::t_number_text: return "number";
                case value::t_string: return "string";
                case value::t_array: return "array";
                case value::t_object: return "object";
            }
            return "value";
        }

        // A path of keys and indexes: "a.b[2].c"
        struct path_step {
            bool index {false};
            std::string key;
            std::size_t position {0};
        };

        inline std::vector<path_step> parse_path(const std::string_view path) {
            std::vector<path_step> steps;
            std::size_t pos = 0;
            while (pos < path.size()) {
                if (path[pos] == '.') {
                    ++pos;
                    continue;
                }
                if (path[pos] == '[') {
                    const auto close = path.find(']', pos);
                    if (close == std::string_view::npos) throw error_type("Invalid path: " + std::string(path));
                    std::size_t index = 0;
                    const auto [ptr, ec] = std::from_chars(path.data() + pos + 1, path.data() + close, index);
                    if (ec != std::errc {} || ptr != path.data() + close) throw error_type("Invalid path: " + std::string(path));
                    steps.push_back({true, {}, index});
                    pos = close + 1;
                    continue;
                }
                const auto end = std::min(path.find('.', pos), path.find('[', pos));
                const auto key = path.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
                steps.push_back({false, std::string(key), 0});
                pos = end == std::string_view::npos ? path.size() : end;
            }
            return steps;
        }

        // The text of a path step up to and including step
        inline std::string path_text(const std::vector<path_step>& steps, const std::size_t last) {
            std::string result;
            for (std::size_t i = 0; i <= last && i < steps.size(); ++i) {
                if (steps[i].index) result.append("[").append(std::to_string(steps[i].position)).append("]");
                else {
                    if (!result.empty()) result.append(".");
                    result.append(steps[i].key);
                }
            }
            return result;
        }

        // Writes v along the steps[first..] path starting at root. The intermediate objects and arrays must exist and
        // be of the right type; only the last step may be new. The full steps list is used for the error paths.
        inline void set_path_from(value& root, const std::vector<path_step>& steps, const std::size_t first, value v) {
            value* current = &root;
            for (std::size_t i = first; i < steps.size(); ++i) {
                const bool last = i + 1 == steps.size();
                const auto at_step = i == 0 ? std::string() : path_text(steps, i - 1);
                if (steps[i].index) {
                    if (!current->is_array()) throw error_type("array", type_name(current->type()), at_step);
                    auto& items = current->as_array();
                    const auto position = steps[i].position;
                    if (last) {
                        if (position < items.size()) items[position] = std::move(v);
                        else if (position == items.size()) items.push_back(std::move(v));
                        else throw error_index(position, items.size(), path_text(steps, i));
                        return;
                    }
                    if (position >= items.size()) throw error_index(position, items.size(), path_text(steps, i));
                    current = &items[position];
                } else {
                    if (!current->is_object()) throw error_type("object", type_name(current->type()), at_step);
                    if (last) {
                        (*current)[steps[i].key] = std::move(v);
                        return;
                    }
                    auto* next = current->find(steps[i].key);
                    if (!next) throw error_no_key(steps[i].key, path_text(steps, i));
                    current = next;
                }
            }
        }

        // JSON Pointer (RFC 6901): "/a/b~1c/0" -> the names "a", "b/c", "0"
        inline std::vector<std::string> parse_pointer(const std::string_view pointer) {
            std::vector<std::string> tokens;
            if (pointer.empty()) return tokens;
            if (pointer.front() != '/') throw error_type("a JSON Pointer that starts with '/'", "\"" + std::string(pointer) + "\"");
            std::size_t pos = 1;
            while (true) {
                const auto end = pointer.find('/', pos);
                const auto raw = pointer.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
                std::string token;
                token.reserve(raw.size());
                for (std::size_t i = 0; i < raw.size(); ++i) {
                    if (raw[i] == '~' && i + 1 < raw.size() && (raw[i + 1] == '0' || raw[i + 1] == '1')) {
                        token.push_back(raw[i + 1] == '0' ? '~' : '/');
                        ++i;
                        continue;
                    }
                    token.push_back(raw[i]);
                }
                tokens.push_back(std::move(token));
                if (end == std::string_view::npos) break;
                pos = end + 1;
            }
            return tokens;
        }

        // The conversions into a container need a complete object: they are defined in json.hpp
        template <typename T> T read_map(const object& members);
        template <typename T> T read_sequence(const array& items);
        template <typename T> bool map_is_readable(const object& members);

        inline const value* pointer_find(const value& root, const std::string_view pointer,
            std::string* missing_key = nullptr) {
            const value* current = &root;
            for (const auto& token : parse_pointer(pointer)) {
                if (current->is_array()) {
                    std::size_t index = 0;
                    const auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), index);
                    if (ec != std::errc {} || ptr != token.data() + token.size())
                        throw error_type("an index", "\"" + token + "\"");
                    if (index >= current->size()) {
                        if (missing_key) *missing_key = token;
                        return nullptr;
                    }
                    current = &(*current)[index];
                } else if (current->is_object()) {
                    current = current->find(token);
                    if (!current) {
                        if (missing_key) *missing_key = token;
                        return nullptr;
                    }
                } else
                    throw error_type("an object or an array", type_name(current->type()));
            }
            return current;
        }
    }

    inline value::value() noexcept = default;
    inline value::value(std::nullptr_t) noexcept {}
    inline value::value(value&& other) noexcept : value_(std::move(other.value_)), type_(other.type_) {
        other.value_ = std::monostate {};
        other.type_ = t_null;
    }
    inline value& value::operator=(value&& other) noexcept {
        if (this != &other) {
            value_ = std::move(other.value_);
            type_ = other.type_;
            other.value_ = std::monostate {};
            other.type_ = t_null;
        }
        return *this;
    }

    inline value::value(const bool v) noexcept : value_(v), type_(t_boolean) {}
    template <detail::json_integer T>
    value::value(const T v) noexcept {
        if constexpr (std::is_signed_v<T>) {
            value_ = static_cast<std::int64_t>(v);
            type_ = t_number;
        } else {
            value_ = static_cast<std::uint64_t>(v);
            type_ = t_u_number;
        }
    }
    inline value::value(const double v) noexcept : value_(v), type_(t_floating) {}
    inline value::value(raw_number v) : value_(std::move(v)), type_(t_number_text) {}
    template <typename E> requires std::is_enum_v<E>
    value::value(const E v) {
        if constexpr (detail::named_enum<E>) {
            const auto name = detail::enum_name_of(v);
            if (!name.empty()) {
                value_ = std::string(name);
                type_ = t_string;
                return;
            }
        }
        *this = value(static_cast<std::underlying_type_t<E>>(v));
    }
    template <typename T> requires detail::sys_time_point<T>
    value::value(const T v) : value(std::string(detail::format_iso8601(v))) {}
    inline value::value(std::string v) noexcept : value_(std::move(v)), type_(t_string) {}
    inline value::value(const std::string_view v) : value_(std::string(v)), type_(t_string) {}
    inline value::value(const char* v) : value_(std::string(v ? v : "")), type_(t_string) {}
    inline value::value(array v) : value_(std::make_unique<array>(std::move(v))), type_(t_array) {}
    inline value::value(std::unique_ptr<array> v) noexcept : value_(std::move(v)), type_(t_array) {}
    inline value::value(std::unique_ptr<object> v) noexcept : value_(std::move(v)), type_(t_object) {}
    inline value::value(const std::initializer_list<value> init) : value_(std::make_unique<array>(init)), type_(t_array) {}

    inline value::value_t value::type() const { return type_; }
    inline bool value::type(const value_t t) const { return type_ == t; }

    inline bool value::is_null() const { return type_ == t_null; }
    inline bool value::is_boolean() const { return type_ == t_boolean; }
    inline bool value::is_number() const { return type_ == t_number; }
    inline bool value::is_u_number() const { return type_ == t_u_number; }
    inline bool value::is_floating() const { return type_ == t_floating; }
    inline bool value::is_number_text() const { return type_ == t_number_text; }
    inline bool value::is_string() const { return type_ == t_string; }
    inline bool value::is_array() const { return type_ == t_array; }
    inline bool value::is_object() const { return type_ == t_object; }

    inline array& value::array_ref() const {
        if (type_ != t_array) throw error_type("array", detail::type_name(type_));
        return *std::get<std::unique_ptr<array>>(value_);
    }

    inline bool value::as_bool() const {
        if (type_ != t_boolean) throw error_type("boolean", detail::type_name(type_));
        return std::get<bool>(value_);
    }

    // The parser keeps a non-negative integer as uint64_t and a negative one as int64_t: an integer of any of the
    // two kinds is returned if it fits into the asked type
    inline std::int64_t value::as_int() const { return as<std::int64_t>(); }
    inline std::uint64_t value::as_uint() const { return as<std::uint64_t>(); }

    inline double value::as_float() const {
        switch (type_) {
            case t_floating: return std::get<double>(value_);
            case t_number: return static_cast<double>(std::get<std::int64_t>(value_));
            case t_u_number: return static_cast<double>(std::get<std::uint64_t>(value_));
            case t_number_text: {
                const auto& text = std::get<raw_number>(value_).text;
                double result = 0;
                const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), result);
                if (ptr == text.data() + text.size() && ec == std::errc{}) return result;
                if (ptr == text.data() + text.size() && ec == std::errc::result_out_of_range) {
                    const bool negative = !text.empty() && text[0] == '-';
                    if (detail::number_text_is_underflow(text)) return negative ? -0.0 : 0.0;
                    return negative ? -std::numeric_limits<double>::max() : std::numeric_limits<double>::max();
                }
                throw error_type("number", "\"" + text + "\"");
            }
            default: throw error_type("number", detail::type_name(type_));
        }
    }

    inline std::string_view value::number_text() const {
        if (type_ != t_number_text) throw error_type("a number text", detail::type_name(type_));
        return std::get<raw_number>(value_).text;
    }

    inline std::string value::as_string(const unsigned indent, const key_order order) const {
        if (type_ == t_string)
            return std::get<std::string>(value_);
        return dump(indent, order);
    }

    inline const array& value::as_array() const & { return array_ref(); }
    inline array& value::as_array() & { return array_ref(); }
    inline array value::as_array() && { return std::move(array_ref()); }

    // A value is converted to T: an integer that fits into T, a floating-point number, a boolean, a text, an array
    // (std::vector, std::list, std::set ...), an object (std::map, std::unordered_map ...), std::optional, a pair or
    // a tuple (from an array), an enum (as its integer), a path, or a structure with from_json()
    template <typename T>
    T value::as() const {
        if constexpr (detail::json_integer<T>) {
            if (type_ == t_number_text) {
                const auto& text = std::get<raw_number>(value_).text;
                T result {};
                const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), result);
                if (ptr == text.data() + text.size() && ec == std::errc{}) return result;
                if (ec == std::errc::result_out_of_range) throw error_type("an integer in the range of the type", text);
                throw error_type("integer", "\"" + text + "\"");
            }
            if (type_ == t_number) {
                const auto v = std::get<std::int64_t>(value_);
                if (!std::in_range<T>(v)) throw error_type("an integer in the range of the type", std::to_string(v));
                return static_cast<T>(v);
            }
            if (type_ == t_u_number) {
                const auto v = std::get<std::uint64_t>(value_);
                if (!std::in_range<T>(v)) throw error_type("an integer in the range of the type", std::to_string(v));
                return static_cast<T>(v);
            }
            throw error_type("integer", detail::type_name(type_));
        }
        else if constexpr (std::is_floating_point_v<T>) {
            return static_cast<T>(as_float());
        }
        else if constexpr (std::same_as<T, bool>) {
            return as_bool();
        }
        else if constexpr (std::same_as<T, std::string>) {
            if (type_ != t_string) throw error_type("string", detail::type_name(type_));
            return std::get<std::string>(value_);
        }
        else if constexpr (std::same_as<T, std::string_view>) {
            static_assert(detail::always_false<T>,
                "as<std::string_view> is not supported: the view would dangle when the value is gone; use std::string");
        }
        else if constexpr (std::same_as<T, object>) {
            return object_ref();
        }
        else if constexpr (std::is_enum_v<T>) {
            if constexpr (detail::named_enum<T>) {
                if (type_ == t_string) {
                    const auto& name = std::get<std::string>(value_);
                    if (const auto found = detail::enum_from_name<T>(name)) return *found;
                    throw error_type("an enum name", "\"" + name + "\"");
                }
            }
            return static_cast<T>(as<std::underlying_type_t<T>>());
        }
        else if constexpr (detail::sys_time_point<T>) {
            if (type_ != t_string) throw error_type("an ISO 8601 date", detail::type_name(type_));
            const auto& text = std::get<std::string>(value_);
            const auto parsed = detail::parse_iso8601_as<T>(text);
            if (!parsed) throw error_type("an ISO 8601 date", "\"" + text + "\"");
            return *parsed;
        }
        else if constexpr (detail::optional_like<T>::value) {
            using element = typename detail::optional_like<T>::element;
            if (is_null()) return std::nullopt;
            return std::optional<element>(as<element>());
        }
        else if constexpr (detail::pair_like<T>::value) {
            using first = typename detail::pair_like<T>::first;
            using second = typename detail::pair_like<T>::second;
            if (!is_array()) throw error_type("array", detail::type_name(type_));
            if (size() != 2) throw error_type("an array of 2", "an array of " + std::to_string(size()));
            return T {at(size_type {0}).template as<first>(), at(size_type {1}).template as<second>()};
        }
        else if constexpr (detail::tuple_like<T>::value) {
            return as_tuple<T>(std::make_index_sequence<detail::tuple_like<T>::size> {});
        }
        else if constexpr (std::same_as<T, std::filesystem::path>) {
            return std::filesystem::path(as<std::string>());
        }
        else if constexpr (detail::unsupported_map_key<T>) {
            static_assert(detail::always_false<T>,
                "as<T>: a map key must be std::string, an owning string type or an integer; std::string_view and pointer keys are not supported");
        }
        else if constexpr (detail::readable_map<T>) {
            if (!is_object()) throw error_type("object", detail::type_name(type_));
            return detail::read_map<T>(object_ref());
        }
        else if constexpr (detail::readable_sequence<T>) {
            if (!is_array()) throw error_type("array", detail::type_name(type_));
            return detail::read_sequence<T>(array_ref());
        }
        else if constexpr (detail::json_readable<T>) {
            T result {};
            from_json(*this, result);
            return result;
        }
        else {
            static_assert(detail::always_false<T>, "as<T>: a JSON value cannot be converted to this type");
        }
    }

    template <typename T>
    T value::as_integral() const {
        static_assert(detail::json_integer<T>, "as_integral needs an integer type");
        return as<T>();
    }

    // True if as<T>() succeeds
    template <typename T, std::size_t... I>
    bool value::tuple_is(const std::index_sequence<I...>) const {
        return (at(I).template is<std::tuple_element_t<I, T>>() && ...);
    }

    template <typename T>
    bool value::is() const {
        if constexpr (detail::json_integer<T>) {
            if (type_ == t_number_text) {
                const auto& text = std::get<raw_number>(value_).text;
                T result {};
                const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), result);
                return ptr == text.data() + text.size() && ec == std::errc{};
            }
            if (type_ == t_number) return std::in_range<T>(std::get<std::int64_t>(value_));
            if (type_ == t_u_number) return std::in_range<T>(std::get<std::uint64_t>(value_));
            return false;
        }
        else if constexpr (std::is_floating_point_v<T>) {
            if (type_ == t_floating || type_ == t_number || type_ == t_u_number) return true;
            if (type_ != t_number_text) return false;
            try {
                (void)as_float();
                return true;
            } catch (const error&) {
                return false;
            }
        }
        else if constexpr (std::same_as<T, bool>) return type_ == t_boolean;
        else if constexpr (std::same_as<T, std::string>) return type_ == t_string;
        else if constexpr (std::same_as<T, object>) return type_ == t_object;
        else if constexpr (std::is_enum_v<T>) {
            if constexpr (detail::named_enum<T>) {
                if (type_ == t_string) return detail::enum_from_name<T>(std::get<std::string>(value_)).has_value();
            }
            return is<std::underlying_type_t<T>>();
        }
        else if constexpr (detail::sys_time_point<T>) {
            return type_ == t_string && detail::parse_iso8601_as<T>(std::get<std::string>(value_)).has_value();
        }
        else if constexpr (detail::optional_like<T>::value) return is_null() || is<typename detail::optional_like<T>::element>();
        else if constexpr (detail::pair_like<T>::value) {
            if (!is_array() || size() != 2) return false;
            using first = typename detail::pair_like<T>::first;
            using second = typename detail::pair_like<T>::second;
            return at(0).template is<first>() && at(1).template is<second>();
        }
        else if constexpr (detail::tuple_like<T>::value) {
            if (!is_array() || size() != detail::tuple_like<T>::size) return false;
            return tuple_is<T>(std::make_index_sequence<detail::tuple_like<T>::size> {});
        }
        else if constexpr (std::same_as<T, std::filesystem::path>) return type_ == t_string;
        else if constexpr (detail::readable_map<T>) {
            if (type_ != t_object) return false;
            return detail::map_is_readable<T>(object_ref());
        }
        else if constexpr (detail::readable_sequence<T>) {
            if (type_ != t_array) return false;
            using element = std::remove_cvref_t<std::ranges::range_value_t<T>>;
            if constexpr (detail::std_array_traits<std::remove_cvref_t<T>>::value) {
                if (size() != detail::std_array_traits<std::remove_cvref_t<T>>::size) return false;
            }
            if constexpr (!std::same_as<element, value>) {
                for (const auto& item : *this)
                    if (!item.template is<element>()) return false;
            }
            return true;
        }
        else if constexpr (detail::json_readable<T>) return type_ == t_object;
        else return false;
    }

    template <typename T>
    bool value::holds() const {
        if constexpr (requires { std::get<T>(std::declval<const storage_t&>()); })
            return std::holds_alternative<T>(value_);
        else
            return false;
    }

    inline value& value::operator=(const value& other) {
        if (this != &other) {
            value temp(other);
            *this = std::move(temp);
        }
        return *this;
    }

    inline value::operator bool() const { return as_bool(); }
    inline value::operator std::int64_t() const { return as_int(); }
    inline value::operator std::uint64_t() const { return as_uint(); }
    inline value::operator double() const { return as_float(); }
    inline value::operator std::string() const { return as_string(); }

    // ---------------------------------------------------------------- array
    inline value::iterator value::begin() { return array_ref().begin(); }
    inline value::iterator value::end() { return array_ref().end(); }
    inline value::const_iterator value::begin() const { return array_ref().cbegin(); }
    inline value::const_iterator value::end() const { return array_ref().cend(); }
    inline value::const_iterator value::cbegin() const { return array_ref().cbegin(); }
    inline value::const_iterator value::cend() const { return array_ref().cend(); }

    inline value& value::at(const size_type index) {
        auto& items = array_ref();
        if (index >= items.size()) throw error_index(index, items.size());
        return items[index];
    }
    inline const value& value::at(const size_type index) const {
        const auto& items = array_ref();
        if (index >= items.size()) throw error_index(index, items.size());
        return items[index];
    }
    inline value& value::operator[](const size_type index) { return at(index); }
    inline const value& value::operator[](const size_type index) const { return at(index); }
    inline value& value::front() { return at(0); }
    inline const value& value::front() const { return at(0); }
    inline value& value::back() { return at(size() - 1); }
    inline const value& value::back() const { return at(size() - 1); }

    inline void value::push_back(const value& v) { array_ref().push_back(v); }
    inline void value::push_back(value&& v) { array_ref().push_back(std::move(v)); }
    template <typename... Args>
    value& value::emplace_back(Args&&... args) { return array_ref().emplace_back(std::forward<Args>(args)...); }
    inline void value::pop_back() {
        auto& items = array_ref();
        if (items.empty()) throw error_index(0, 0, "the array is empty");
        items.pop_back();
    }
    inline value::iterator value::insert(const const_iterator pos, value v) { return array_ref().insert(pos, std::move(v)); }
    inline value::iterator value::erase(const const_iterator pos) { return array_ref().erase(pos); }
    inline void value::reserve(const size_type count) { array_ref().reserve(count); }

    inline value value::empty_array() {
        return std::make_unique<array>();
    }

    // ---------------------------------------------------------------- reading with a default (J2)
    template <typename T>
    std::optional<T> value::try_as() const {
        try {
            return as<T>();
        } catch (const error&) {
            return std::nullopt;
        }
    }

    template <typename T>
    std::optional<T> value::try_at(const size_type index) const {
        if (!is_array() || index >= size()) return std::nullopt;
        return at(index).try_as<T>();
    }

    template <typename T>
    T value::get(const size_type index, T default_value) const {
        if (!is_array()) throw error_type("array", detail::type_name(type_));
        if (index >= size()) return default_value;
        return at(index).as<T>();
    }

    template <typename T>
    T value::value_or(T default_value) const {
        if (const auto found = try_as<T>()) return *found;
        return default_value;
    }

    template <typename T>
    T value::value_or(const std::string_view path, T default_value) const {
        const auto* found = find_path(path);
        if (!found) return default_value;
        return found->value_or<T>(std::move(default_value));
    }

    template <typename T, std::size_t... I>
    T value::as_tuple(const std::index_sequence<I...>) const {
        if (!is_array()) throw error_type("array", detail::type_name(type_));
        if (size() != sizeof...(I))
            throw error_type("an array of " + std::to_string(sizeof...(I)), "an array of " + std::to_string(size()));
        return T {at(I).template as<std::tuple_element_t<I, T>>()...};
    }

    // ---------------------------------------------------------------- building (J13)
    inline const object& value::members() const { return object_ref(); }
    inline object& value::members() { return object_ref(); }
    inline const array& value::items() const { return array_ref(); }
    inline array& value::items() { return array_ref(); }

    inline value& value::push(const value& v) {
        if (is_null()) *this = empty_array();
        push_back(v);
        return *this;
    }

    inline value& value::push(value&& v) {
        if (is_null()) *this = empty_array();
        push_back(std::move(v));
        return *this;
    }

    template <typename T, typename... Args>
    value& value::push(T&& first, Args&&... rest) {
        push(value(std::forward<T>(first)));
        (push(value(std::forward<Args>(rest))), ...);
        return *this;
    }

    inline const value& value::at_pointer(const std::string_view pointer) const {
        std::string missing_key;
        const auto* found = detail::pointer_find(*this, pointer, &missing_key);
        if (!found) throw error_no_key(std::move(missing_key), std::string(pointer));
        return *found;
    }

    inline const value* value::find_pointer(const std::string_view pointer) const {
        return detail::pointer_find(*this, pointer);
    }

    // ---------------------------------------------------------------- writing by a path (J3)
    inline void value::set_path(const std::string_view path, value v) {
        const auto steps = detail::parse_path(path);
        if (steps.empty()) throw error_type("a non-empty path", "\"\"");
        detail::set_path_from(*this, steps, 0, std::move(v));
    }

    inline value& value::emplace_path(const std::string_view path) {
        const auto steps = detail::parse_path(path);
        if (steps.empty()) throw error_type("a non-empty path", "\"\"");
        value* current = this;
        for (std::size_t i = 0; i < steps.size(); ++i) {
            const auto at_step = i == 0 ? std::string() : detail::path_text(steps, i - 1);
            if (steps[i].index) {
                if (current->is_null()) *current = empty_array();
                if (!current->is_array()) throw error_type("array", detail::type_name(current->type()), at_step);
                auto& items = *std::get<std::unique_ptr<array>>(current->value_);
                const auto position = steps[i].position;
                if (position > items.size()) throw error_index(position, items.size(), detail::path_text(steps, i));
                if (position == items.size()) items.emplace_back();
                current = &items[position];
            } else {
                if (current->is_null()) *current = empty_object();
                if (!current->is_object()) throw error_type("object", detail::type_name(current->type()), at_step);
                current = &(*current)[steps[i].key];
            }
        }
        return *current;
    }

    template <typename... Args>
    value& value::emplace_path(const std::string_view path, Args&&... args) {
        value& target = emplace_path(path);
        target = value(std::forward<Args>(args)...);
        return target;
    }
}
#endif //ASHPRENGER_VALUE_HPP