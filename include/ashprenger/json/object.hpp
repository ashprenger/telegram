// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// JSON object, its order-preserving storage and the DOM parser.

#ifndef ASHPRENGER_OBJECT_HPP
#define ASHPRENGER_OBJECT_HPP

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <istream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include <ashprenger/containers/unordered_map.hpp>
#include "value.hpp"
#include "errors.hpp"

namespace ashprenger::json {
    // The hash of the names of an object: transparent, so that a lookup by string_view does not build a std::string
    struct string_hash {
        using is_transparent = void;
        [[nodiscard]] std::size_t operator()(const std::string& name) const noexcept { return std::hash<std::string_view> {}(name); }
        [[nodiscard]] std::size_t operator()(const std::string_view name) const noexcept { return std::hash<std::string_view> {}(name); }
        [[nodiscard]] std::size_t operator()(const char* name) const noexcept { return std::hash<std::string_view> {}(name); }
    };

    using object_map = unordered_map<std::string, value, string_hash, std::equal_to<>>;

    // A JSON object: the members by name. The order the members were added in is kept and is available as
    // key_order::insertion (J9).
    class object : public object_map {
        using base = object_map;
        friend class value;
    public:
        // Construction and assignment copy/move the members together with the key order.
        object() = default;
        object(const object&) = default;
        object(object&&) noexcept = default;
        object& operator=(const object&) = default;
        object& operator=(object&&) noexcept = default;
        object(std::initializer_list<value_type> init);

        ~object() override = default;

        // ---------------------------------------------------------------- the members that keep the order of keys
        value& operator[](const std::string& name) {
            auto [it, inserted] = map_.try_emplace(name);
            if (inserted) {
                try {
                    note_key(it->first);
                } catch (...) {
                    map_.erase(it);
                    throw;
                }
            }
            return it->second;
        }
        value& operator[](std::string&& name) {
            auto [it, inserted] = map_.try_emplace(std::move(name));
            if (inserted) {
                try {
                    note_key(it->first);
                } catch (...) {
                    map_.erase(it);
                    throw;
                }
            }
            return it->second;
        }
        // From any container of keys and values, see value(map): object(std::map<std::string, int>{...})
        template <detail::json_map M> requires (!std::derived_from<std::remove_cvref_t<M>, object_map>)
        object(M&& map);

        std::pair<iterator, bool> insert(const value_type& member);
        std::pair<iterator, bool> insert(value_type&& member);
        template <typename P> std::pair<iterator, bool> insert(P&& member) {
            const auto result = map_.insert(std::forward<P>(member));
            note_key(result.first->first);
            return result;
        }
        iterator insert(const_iterator hint, const value_type& member);
        iterator insert(const_iterator hint, value_type&& member);
        insert_return_type insert(node_type&& node) {
            auto result = map_.insert(std::move(node));
            if (result.inserted) note_key(result.position->first);
            return result;
        }
        iterator insert(const_iterator hint, node_type&& node) {
            const auto result = map_.insert(hint, std::move(node));
            if (result != map_.end()) note_key(result->first);
            return result;
        }
        template <typename InputIt> void insert(InputIt first, InputIt last) {
            for (; first != last; ++first) insert(*first);
        }
        void insert(std::initializer_list<value_type> members) {
            for (const auto& member : members) insert(member);
        }

        template <typename M> std::pair<iterator, bool> insert_or_assign(const std::string& name, M&& member) {
            const auto result = map_.insert_or_assign(name, std::forward<M>(member));
            note_key(result.first->first);
            return result;
        }
        template <typename M> std::pair<iterator, bool> insert_or_assign(std::string&& name, M&& member) {
            const auto result = map_.insert_or_assign(std::move(name), std::forward<M>(member));
            note_key(result.first->first);
            return result;
        }

        template <typename... Args> std::pair<iterator, bool> emplace(Args&&... args) {
            const auto result = map_.emplace(std::forward<Args>(args)...);
            note_key(result.first->first);
            return result;
        }
        template <typename... Args> iterator emplace_hint(const_iterator hint, Args&&... args) {
            const auto result = map_.emplace_hint(hint, std::forward<Args>(args)...);
            note_key(result->first);
            return result;
        }
        template <typename... Args> std::pair<iterator, bool> try_emplace(const std::string& name, Args&&... args) {
            const auto result = map_.try_emplace(name, std::forward<Args>(args)...);
            note_key(result.first->first);
            return result;
        }
        template <typename... Args> std::pair<iterator, bool> try_emplace(std::string&& name, Args&&... args) {
            const auto result = map_.try_emplace(std::move(name), std::forward<Args>(args)...);
            note_key(result.first->first);
            return result;
        }

        iterator erase(const_iterator position);
        iterator erase(const_iterator first, const_iterator last);
        size_type erase(const std::string& name);
        void clear() noexcept;
        node_type extract(const_iterator position);
        node_type extract(const std::string& name);

        // J16: swap and merge keep the order of the keys (keys_ and key_index_) as well
        void swap(object& other) noexcept(noexcept(map_.swap(other.map_))) {
            map_.swap(other.map_);
            keys_.swap(other.keys_);
            key_index_.swap(other.key_index_);
        }
        friend void swap(object& lhs, object& rhs) noexcept(noexcept(lhs.swap(rhs))) { lhs.swap(rhs); }

        void merge(object& source) { merge_from(source); }
        void merge(object&& source) { merge_from(source); }

        // Keep key_list() in sync even when erase_if is called unqualified on a json::object
        template <typename Pred>
        friend size_type erase_if(object& container, Pred pred) {
            size_type removed = 0;
            std::unordered_set<std::string> erased_names;
            const auto sync = [&container, &erased_names] {
                for (const auto& name : erased_names)
                    if (!container.map_.contains(name)) container.key_index_.erase(name);
                std::erase_if(container.keys_, [&](const std::string& name) {
                    return erased_names.contains(name) && !container.map_.contains(name);
                });
            };
            try {
                for (auto it = container.map_.begin(); it != container.map_.end();) {
                    if (pred(*it)) {
                        erased_names.insert(it->first);
                        it = container.map_.erase(it);
                        ++removed;
                    } else {
                        ++it;
                    }
                }
            } catch (...) {
                sync();
                throw;
            }
            sync();
            return removed;
        }

        // The names in the order they were added in
        [[nodiscard]] const std::vector<std::string>& key_list() const noexcept { return keys_; }

        // The members in the order they were added; used by key_order::insertion
        // o.set("port", 587).set("hosts", hosts) - operator[] with a value, for a chain
        template <typename T> object& set(const std::string& name, T&& member) {
            insert_or_assign(name, value(std::forward<T>(member)));
            return *this;
        }

        [[nodiscard]] std::string as_string(unsigned indent = 0, key_order order = key_order::sorted) const;
        [[nodiscard]] std::string dump(const print_options& options = {}) const;
        [[nodiscard]] std::string dump(unsigned indent, key_order order = key_order::sorted, bool ensure_ascii = false) const;
        void dump_to(std::string& out, const print_options& options = {}, unsigned level = 0) const;
        friend std::istream& operator>>(std::istream& is, object& o);
        explicit operator std::string() const;

        // The member as T; the default if there is no member or it is null; error_type if it has another type
        template <typename T> [[nodiscard]] T get(std::string_view name, T default_value) const;
        // The member as T and a flag that is true only when the member exists but has another type (never throws)
        template <typename T> [[nodiscard]] std::pair<std::optional<T>, bool> try_get(std::string_view name) const;
        // The member as T; the default if there is no member; nothing if the member has another type than the default (never throws)
        template <typename T> [[nodiscard]] std::optional<T> try_get_or(std::string_view name, T default_value) const;
        // nullptr if there is no such member
        [[nodiscard]] const value* find_value(std::string_view name) const;
        [[nodiscard]] value* find_value(std::string_view name);

        // See value::at_path
        [[nodiscard]] const value& at_path(std::string_view path) const;
        [[nodiscard]] const value* find_path(std::string_view path) const;
        [[nodiscard]] value& at_path(std::string_view path);
        [[nodiscard]] value* find_path(std::string_view path);
        void set_path(std::string_view path, value v);

        // The text must be one object (error_parsing otherwise)
        static object parse(std::string_view text, const parse_options& options = {});

        bool operator==(const object& other) const;

    private:
        // J16: direct access to the storage would let a change bypass keys_; every mutation goes through the methods
        using base::underlying;

        std::vector<std::string> keys_;
        // The same names as in keys_, for an O(1) "is this name already in the order" check
        std::unordered_set<std::string> key_index_;

        void merge_from(object& source) {
            map_.merge(source.map_);
            // The nodes moved from source keep their order; if the name was already in this object, it was not moved
            for (const auto& name : source.keys_)
                if (!source.map_.contains(name)) note_key(name);
            for (const auto& member : map_) note_key(member.first);
            std::erase_if(source.keys_, [&source](const std::string& name) { return !source.map_.contains(name); });
            std::unordered_set<std::string> rebuilt;
            rebuilt.reserve(source.keys_.size());
            for (const auto& name : source.keys_) rebuilt.insert(name);
            source.key_index_.swap(rebuilt);
        }

        void note_key(const std::string& name) {
            if (key_index_.insert(name).second) {
                try {
                    keys_.push_back(name);
                } catch (...) {
                    key_index_.erase(name);
                    throw;
                }
            }
        }
        void forget_key(const std::string& name) {
            if (key_index_.erase(name) != 0) std::erase(keys_, name);
        }
    };

    inline object::object(const std::initializer_list<value_type> init) {
        for (const auto& member : init) insert(member);
    }

    inline std::pair<object::iterator, bool> object::insert(const value_type& member) {
        const auto result = map_.insert(member);
        note_key(result.first->first);
        return result;
    }

    inline std::pair<object::iterator, bool> object::insert(value_type&& member) {
        const auto result = map_.insert(std::move(member));
        note_key(result.first->first);
        return result;
    }

    inline object::iterator object::insert(const_iterator hint, const value_type& member) {
        const auto result = map_.insert(hint, member);
        note_key(result->first);
        return result;
    }

    inline object::iterator object::insert(const_iterator hint, value_type&& member) {
        const auto result = map_.insert(hint, std::move(member));
        note_key(result->first);
        return result;
    }

    inline object::iterator object::erase(const_iterator position) {
        const std::string name = position->first;
        const auto next = map_.erase(position);
        forget_key(name);
        return next;
    }

    inline object::iterator object::erase(const_iterator first, const_iterator last) {
        std::unordered_set<std::string> names;
        for (auto it = first; it != last; ++it) names.insert(it->first);
        const auto next = map_.erase(first, last);
        for (const auto& name : names) key_index_.erase(name);
        std::erase_if(keys_, [&names](const std::string& name) { return names.contains(name); });
        return next;
    }

    inline object::size_type object::erase(const std::string& name) {
        forget_key(name);
        return map_.erase(name);
    }

    inline void object::clear() noexcept {
        keys_.clear();
        key_index_.clear();
        map_.clear();
    }

    inline object::node_type object::extract(const_iterator position) {
        const std::string name = position->first;
        forget_key(name);
        return map_.extract(position);
    }

    inline object::node_type object::extract(const std::string& name) {
        forget_key(name);
        return map_.extract(name);
    }

    inline std::string object::as_string(const unsigned indent, const key_order order) const {
        return dump({indent, order});
    }

    inline std::string object::dump(const print_options& options) const {
        std::string result;
        dump_to(result, options, 0);
        return result;
    }

    inline std::string object::dump(const unsigned indent, const key_order order, const bool ensure_ascii) const {
        return dump({indent, order, ensure_ascii});
    }

    inline object::operator std::string() const {
        return as_string();
    }

    // The text must be one object; if it is not JSON, nothing is read into o (failbit, no exception)
    inline std::istream& operator>>(std::istream& is, object& o) {
        const std::string source {std::istreambuf_iterator<char>(is), std::istreambuf_iterator<char>()};
        try {
            o = object::parse(source);
        } catch (const error&) {
            is.setstate(std::ios::failbit);
        }
        return is;
    }

    // ------------------------------------------------------------------ the parser
    namespace detail {
        inline void append_utf8(std::string& out, const std::uint32_t code) {
            if (code < 0x80) out.push_back(static_cast<char>(code));
            else if (code < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
            } else if (code < 0x10000) {
                out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xF0 | (code >> 18)));
                out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
            }
        }

        // The length of the UTF-8 character at text[pos] is detail::utf8_length (see value.hpp)

        // The JSON of RFC 8259; any value may be at the top
        class parser {
        public:
            parser(const std::string_view text, const parse_options& options) : text_(text), options_(options) {}

            value parse_document() {
                check_document_size();
                skip_ws();
                value result = read_value();
                skip_ws();
                if (pos_ != text_.size()) fail("Text after the end of the JSON.");
                return result;
            }

            [[noreturn]] void fail(const std::string_view reason) const { fail_at(reason, pos_); }

        private:
            std::string_view text_;
            std::size_t pos_ {0};
            std::size_t depth_ {0};
            std::size_t values_ {0};
            parse_options options_;

            [[noreturn]] void fail_at(const std::string_view reason, const std::size_t offset) const {
                std::size_t line = 1, column = 1;
                for (std::size_t i = 0; i < offset && i < text_.size(); ++i) {
                    if (text_[i] == '\n') {
                        ++line;
                        column = 1;
                    } else
                        ++column;
                }
                throw error_parsing(reason, line, column, offset);
            }

            void check_document_size() const {
                if (options_.max_document_size != 0 && text_.size() > options_.max_document_size)
                    throw error_parsing("The document is longer than parse_options::max_document_size (" +
                        std::to_string(options_.max_document_size) + ").", 1, 1, 0);
            }

            // The white space of JSON: space, tab, LF and CR only; with allow_comments // and /* */ as well
            void skip_ws() {
                while (pos_ < text_.size()) {
                    const char c = text_[pos_];
                    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                        ++pos_;
                        continue;
                    }
                    if (!options_.allow_comments || c != '/') return;
                    if (pos_ + 1 >= text_.size()) fail("A comment is not closed.");
                    if (text_[pos_ + 1] == '/') {
                        pos_ += 2;
                        while (pos_ < text_.size() && text_[pos_] != '\n') ++pos_;
                        continue;
                    }
                    if (text_[pos_ + 1] == '*') {
                        const auto begin = pos_;
                        const auto end = text_.find("*/", pos_ + 2);
                        if (end == std::string_view::npos) fail_at("A comment is not closed.", begin);
                        pos_ = end + 2;
                        continue;
                    }
                    fail("Invalid comment.");
                }
            }

            [[nodiscard]] bool at_char(const char c) const { return pos_ < text_.size() && text_[pos_] == c; }

            void expect_word(const std::string_view word) {
                if (text_.substr(pos_, word.size()) != word) fail("Invalid literal.");
                pos_ += word.size();
            }

            void enter() {
                if (++depth_ > options_.max_depth) fail("Too deep nesting.");
            }

            // The limit of parse_options::max_string_size
            void check_string_size(const std::size_t size, const std::size_t offset) const {
                if (options_.max_string_size != 0 && size > options_.max_string_size)
                    fail_at("The string is longer than parse_options::max_string_size (" + std::to_string(options_.max_string_size) + ").", offset);
            }

            // The number of the values of the document, for parse_options::max_size
            void count_value() {
                if (options_.max_size != 0 && ++values_ > options_.max_size)
                    fail("Too many values: the limit of parse_options::max_size is " + std::to_string(options_.max_size) + ".");
            }

            value read_value() {
                if (pos_ >= text_.size()) fail("A value is expected.");
                count_value();
                switch (text_[pos_]) {
                    case 'n': expect_word("null"); return {};
                    case 't': expect_word("true"); return true;
                    case 'f': expect_word("false"); return false;
                    case '"': return read_string();
                    case '[': return read_array();
                    case '{': return value(std::make_unique<object>(read_object()));
                    default: return read_number();
                }
            }

            static std::optional<std::uint32_t> hex4(const std::string_view text, const std::size_t pos) {
                if (pos + 4 > text.size()) return std::nullopt;
                std::uint32_t code = 0;
                for (std::size_t i = pos; i < pos + 4; ++i) {
                    const char c = text[i];
                    code <<= 4;
                    if (c >= '0' && c <= '9') code |= static_cast<std::uint32_t>(c - '0');
                    else if (c >= 'a' && c <= 'f') code |= static_cast<std::uint32_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') code |= static_cast<std::uint32_t>(c - 'A' + 10);
                    else return std::nullopt;
                }
                return code;
            }

        public:
            std::string read_string() {
                if (!at_char('"')) fail("A string is expected.");
                ++pos_;
                const auto start = pos_;
                std::string result;
                while (true) {
                    if (pos_ >= text_.size()) fail("The string is not closed.");
                    const char c = text_[pos_];
                    if (c == '"') {
                        ++pos_;
                        return result;
                    }
                    if (static_cast<unsigned char>(c) < 0x20) fail("A control character in a string must be escaped.");
                    if (c != '\\') {
                        const auto length = detail::utf8_length(text_, pos_);
                        if (length == 0) fail("Invalid UTF-8.");
                        result.append(text_.substr(pos_, length));
                        pos_ += length;
                        check_string_size(result.size(), start);
                        continue;
                    }

                    const auto escape = pos_++;
                    if (pos_ >= text_.size()) fail("The string is not closed.");
                    switch (text_[pos_++]) {
                        case '"': result.push_back('"'); break;
                        case '\\': result.push_back('\\'); break;
                        case '/': result.push_back('/'); break;
                        case 'b': result.push_back('\b'); break;
                        case 'f': result.push_back('\f'); break;
                        case 'n': result.push_back('\n'); break;
                        case 'r': result.push_back('\r'); break;
                        case 't': result.push_back('\t'); break;
                        case 'u': {
                            auto code = hex4(text_, pos_);
                            if (!code) fail_at("Invalid \\u escape.", escape);
                            pos_ += 4;
                            if (*code >= 0xD800 && *code <= 0xDBFF) {
                                // The first half of a surrogate pair: the second one must follow
                                if (text_.substr(pos_, 2) != "\\u") fail_at("A lone surrogate.", escape);
                                const auto low = hex4(text_, pos_ + 2);
                                if (!low || *low < 0xDC00 || *low > 0xDFFF) fail_at("A lone surrogate.", escape);
                                pos_ += 6;
                                *code = 0x10000 + ((*code - 0xD800) << 10) + (*low - 0xDC00);
                            } else if (*code >= 0xDC00 && *code <= 0xDFFF)
                                fail_at("A lone surrogate.", escape);
                            append_utf8(result, *code);
                            break;
                        }
                        default: fail_at("Invalid escape.", escape);
                    }
                    check_string_size(result.size(), start);
                }
            }

        private:
            // -?(0|[1-9][0-9]*)(.[0-9]+)?([eE][+-]?[0-9]+)?
            value read_number() {
                const auto start = pos_;
                const auto digit = [this](const std::size_t p) { return p < text_.size() && text_[p] >= '0' && text_[p] <= '9'; };
                std::size_t p = pos_;
                if (p < text_.size() && text_[p] == '-') ++p;
                if (!digit(p)) fail("A value is expected.");
                if (text_[p] == '0') ++p;
                else while (digit(p)) ++p;

                bool integer = true;
                if (p < text_.size() && text_[p] == '.') {
                    integer = false;
                    if (!digit(++p)) fail_at("A digit is expected after '.'.", p);
                    while (digit(p)) ++p;
                }
                if (p < text_.size() && (text_[p] == 'e' || text_[p] == 'E')) {
                    integer = false;
                    ++p;
                    if (p < text_.size() && (text_[p] == '+' || text_[p] == '-')) ++p;
                    if (!digit(p)) fail_at("A digit is expected in the exponent.", p);
                    while (digit(p)) ++p;
                }
                pos_ = p;

                const char* begin = text_.data() + start;
                const char* end = text_.data() + p;
                if (integer) {
                    // An integer that does not fit into 64 bits is kept as double, or as its text when asked (J14)
                    bool fitted = false;
                    if (*begin == '-') {
                        std::int64_t v {};
                        const auto [ptr, ec] = std::from_chars(begin, end, v);
                        if (ec == std::errc{} && ptr == end) return v;
                        fitted = ec != std::errc::result_out_of_range;
                    } else {
                        std::uint64_t v {};
                        const auto [ptr, ec] = std::from_chars(begin, end, v);
                        if (ec == std::errc{} && ptr == end) return v;
                        fitted = ec != std::errc::result_out_of_range;
                    }
                    (void) fitted;
                    if (options_.keep_number_text) return value(raw_number {std::string(begin, end)});
                }
                double v {};
                const auto [ptr, ec] = std::from_chars(begin, end, v);
                if (ptr != end || (ec != std::errc{} && ec != std::errc::result_out_of_range)) fail_at("Invalid number.", start);
                // Too big or too small for double: as near as double can be (infinity is not JSON, the biggest is kept)
                if (ec == std::errc::result_out_of_range) {
                    const bool tiny = detail::number_text_is_underflow(std::string_view(begin, static_cast<std::size_t>(end - begin)));
                    v = tiny ? 0.0 : std::numeric_limits<double>::max();
                    if (*begin == '-') v = -v;
                }
                return v;
            }

            value read_array() {
                enter();
                ++pos_;     // '['
                auto items = std::make_unique<array>();
                skip_ws();
                if (at_char(']')) {
                    ++pos_;
                    --depth_;
                    return value(std::move(items));
                }
                while (true) {
                    skip_ws();
                    items->push_back(read_value());
                    skip_ws();
                    if (at_char(',')) {
                        const auto comma = pos_++;
                        skip_ws();
                        if (options_.allow_trailing_commas && at_char(']')) break;
                        if (at_char(']')) fail_at("A value is expected after ',' (allow_trailing_commas is off).", comma);
                        continue;
                    }
                    if (at_char(']')) break;
                    fail("',' or ']' is expected.");
                }
                ++pos_;
                --depth_;
                return value(std::move(items));
            }

        public:
            object read_object() {
                if (!at_char('{')) fail("An object is expected.");
                enter();
                ++pos_;
                object result;
                skip_ws();
                if (at_char('}')) {
                    ++pos_;
                    --depth_;
                    return result;
                }
                while (true) {
                    skip_ws();
                    if (!at_char('"')) fail("A key is expected.");
                    const auto key_at = pos_;
                    auto key = read_string();
                    if (options_.duplicate_key == duplicate_keys::error) count_value();
                    skip_ws();
                    if (!at_char(':')) fail("':' is expected.");
                    ++pos_;
                    skip_ws();
                    if (result.contains(key)) {
                        if (options_.duplicate_key == duplicate_keys::error)
                            fail_at("A repeated key: \"" + key + "\".", key_at);
                        if (options_.duplicate_key == duplicate_keys::last)
                            result.insert_or_assign(std::move(key), read_value());
                        else
                            (void)read_value();     // the first one wins, but the text is still read
                    } else
                        result.insert_or_assign(std::move(key), read_value());
                    skip_ws();
                    if (at_char(',')) {
                        const auto comma = pos_++;
                        skip_ws();
                        if (options_.allow_trailing_commas && at_char('}')) break;
                        if (at_char('}')) fail_at("A key is expected after ',' (allow_trailing_commas is off).", comma);
                        continue;
                    }
                    if (at_char('}')) break;
                    fail("',' or '}' is expected.");
                }
                ++pos_;
                --depth_;
                return result;
            }

            object parse_object_document() {
                check_document_size();
                skip_ws();
                if (!at_char('{')) fail("The text must be an object.");
                object result = read_object();
                skip_ws();
                if (pos_ != text_.size()) fail("Text after the end of the JSON.");
                return result;
            }
        };

        // A path of keys and indexes: "a.b[2].c", already parsed by detail::parse_path into steps. The walk starts at
        // steps[first] and uses full_path (the path as the caller wrote it) in the errors.
        inline const value* walk_path(const value* current, const std::vector<path_step>& steps, const std::size_t first,
            const std::string_view full_path, const bool throw_errors) {
            for (std::size_t i = first; i < steps.size(); ++i) {
                if (steps[i].index) {
                    if (!current->is_array()) {
                        if (throw_errors) throw error_type("array", type_name(current->type()), std::string(full_path));
                        return nullptr;
                    }
                    const auto index = steps[i].position;
                    if (index >= current->size()) {
                        if (throw_errors) throw error_index(index, current->size(), std::string(full_path));
                        return nullptr;
                    }
                    current = &(*current)[index];
                } else {
                    if (!current->is_object()) {
                        if (throw_errors) throw error_type("object", type_name(current->type()), std::string(full_path));
                        return nullptr;
                    }
                    const auto* next = current->find(steps[i].key);
                    if (!next) {
                        if (throw_errors) throw error_no_key(steps[i].key, std::string(full_path));
                        return nullptr;
                    }
                    current = next;
                }
            }
            return current;
        }
    }

    inline object object::parse(const std::string_view text, const parse_options& options) {
        return detail::parser(text, options).parse_object_document();
    }

    inline const value* object::find_value(const std::string_view name) const {
        const auto it = map_.find(name);
        return it == map_.end() ? nullptr : &it->second;
    }

    inline value* object::find_value(const std::string_view name) {
        const auto it = map_.find(name);
        return it == map_.end() ? nullptr : &it->second;
    }

    template <typename T>
    T object::get(const std::string_view name, T default_value) const {
        const auto* member = find_value(name);
        if (!member || member->is_null()) return default_value;
        return member->as<T>();
    }

    template <typename T>
    std::pair<std::optional<T>, bool> object::try_get(const std::string_view name) const {
        const auto* member = find_value(name);
        if (!member) return {std::nullopt, false};
        auto found = member->try_as<T>();
        if (!found) return {std::nullopt, true};
        return {std::move(found), false};
    }

    template <typename T>
    std::optional<T> object::try_get_or(const std::string_view name, T default_value) const {
        const auto* member = find_value(name);
        if (!member) return std::optional<T>(std::move(default_value));
        return member->try_as<T>();
    }

    // The first step is the name of a member of this object, the rest is a path in it. As in value::set_path, the
    // intermediate objects must exist; only the last step may be new.
    inline void object::set_path(const std::string_view path, value v) {
        const auto steps = detail::parse_path(path);
        if (steps.empty()) throw error_type("a non-empty path", "\"\"");
        if (steps[0].index) throw error_type("array", "object");
        if (steps.size() == 1) {
            (*this)[steps[0].key] = std::move(v);
            return;
        }
        auto* member = find_value(steps[0].key);
        if (!member) throw error_no_key(steps[0].key, detail::path_text(steps, 0));
        detail::set_path_from(*member, steps, 1, std::move(v));
    }

    inline bool object::operator==(const object& other) const {
        if (map_.size() != other.map_.size()) return false;
        for (const auto& [key, member] : map_) {
            const auto* theirs = other.find_value(key);
            if (!theirs || !(member == *theirs)) return false;
        }
        return true;
    }
}
#endif //ASHPRENGER_OBJECT_HPP