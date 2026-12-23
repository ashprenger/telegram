// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// JSON implementation: parsing, printing, stream operators, literals, structure helpers and formatter.

#ifndef ASHPRENGER_JSON_HPP
#define ASHPRENGER_JSON_HPP

#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <istream>
#include <iterator>
#include <limits>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>

#include "value.hpp"
#include "object.hpp"
#include "sax.hpp"

#if __has_include(<format>)
#include <format>
#endif


namespace ashprenger::json {
    namespace detail {
        [[noreturn]] inline void document_too_long(const std::size_t limit) {
            throw error_parsing("The document is longer than parse_options::max_document_size (" +
                std::to_string(limit) + ").", 1, 1, 0);
        }

        inline std::string read_source(std::istream& stream, const std::size_t max_size = 0) {
            std::string result;
            auto* buffer = stream.rdbuf();
            if (!buffer) return result;
            char chunk[8192];
            while (true) {
                const auto count = buffer->sgetn(chunk, static_cast<std::streamsize>(sizeof chunk));
                if (count <= 0) break;
                const auto bytes = static_cast<std::size_t>(count);
                if (max_size != 0 && bytes > max_size - result.size()) document_too_long(max_size);
                result.append(chunk, bytes);
            }
            return result;
        }

        inline std::string read_file(const std::filesystem::path& path, const std::size_t max_size = 0) {
            std::ifstream file(path, std::ios::binary);
            if (!file) throw error("Cannot open the file: " + path.string());
            return read_source(file, max_size);
        }
    }

    // ---- top-level parsing API ---------------------------------------------------------------------
    // The text must be one object (the usual case of the library); see parse_value for any JSON
    inline object parse(const std::string_view source, const parse_options& options = {}) {
        return object::parse(source, options);
    }

    inline object parse(std::istream& stream, const parse_options& options = {}) {
        return object::parse(detail::read_source(stream, options.max_document_size), options);
    }

    inline object parse_file(const std::filesystem::path& path, const parse_options& options = {}) {
        return object::parse(detail::read_file(path, options.max_document_size), options);
    }

    // Any JSON text (RFC 8259): an object, an array, a string, a number, true, false or null
    inline value parse_value(const std::string_view source, const parse_options& options = {}) {
        return detail::parser(source, options).parse_document();
    }

    inline value parse_value(std::istream& stream, const parse_options& options = {}) {
        return parse_value(detail::read_source(stream, options.max_document_size), options);
    }

    inline value parse_value_file(const std::filesystem::path& path, const parse_options& options = {}) {
        return parse_value(detail::read_file(path, options.max_document_size), options);
    }

    inline value::~value() = default;

    namespace detail {
        // An element of a container: moved out of a container that is a temporary
        template <typename Container, typename Element>
        decltype(auto) element_of(Element&& element) {
            if constexpr (std::is_rvalue_reference_v<Container&&> && !std::ranges::borrowed_range<Container>)
                return std::move(element);
            else
                return std::forward<Element>(element);
        }

        // The merge itself; patch must not point into target (value::merge takes a snapshot first)
        inline void merge_patch(value& target, const value& patch) {
            if (!patch.is_object()) {
                target = patch;
                return;
            }
            if (!target.is_object()) target = value::empty_object();
            for (const auto& [key, member] : patch.as_object()) {
                if (member.is_null()) {
                    target.as_object().erase(key);
                    continue;
                }
                auto* existing = target.find(key);
                if (existing && existing->is_object() && member.is_object()) {
                    merge_patch(*existing, member);
                    continue;
                }
                target[key] = member;
            }
        }
    }

    template <detail::json_sequence R>
    value::value(R&& container) : value(std::make_unique<array>()) {
        auto& items = *std::get<std::unique_ptr<array>>(value_);
        if constexpr (std::ranges::sized_range<R>) items.reserve(std::ranges::size(container));
        for (auto&& item : container)
            items.emplace_back(detail::element_of<R>(item));
    }

    template <detail::json_map M>
    value::value(M&& map) : value(std::make_unique<object>(std::forward<M>(map))) {}

    template <detail::json_map M> requires (!std::derived_from<std::remove_cvref_t<M>, object_map>)
    object::object(M&& map) {
        if constexpr (std::ranges::sized_range<M>) map_.reserve(std::ranges::size(map));
        for (auto&& [key, item] : map)
            insert_or_assign(detail::key_text(key), value(detail::element_of<M>(item)));
    }

    inline value::value(const object& v) : value_(std::make_unique<object>(v)), type_(t_object) {}
    inline value::value(object&& v) : value_(std::make_unique<object>(std::move(v))), type_(t_object) {}

    inline value::value(const value& other) : type_(other.type_) {
        // ReSharper disable once CppUseFamiliarTemplateSyntaxForGenericLambdas
        std::visit([this](const auto& arg) {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, std::unique_ptr<array>>)
                value_ = std::make_unique<array>(*arg);
            else if constexpr (std::is_same_v<T, std::unique_ptr<object>>)
                value_ = std::make_unique<object>(*arg);
            else
                value_ = arg;
        }, other.value_);
    }

    namespace detail {
        // The shortest text that is read back as the same double; always with '.' or 'e', so that it is read as a
        // floating-point number again. NaN and infinity are not JSON: null.
        inline std::string format_double(const double v) {
            if (!std::isfinite(v)) return "null";
            char buffer[32];
            const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), v);
            std::string result(buffer, ec == std::errc{} ? ptr : buffer);
            if (result.find_first_of(".eE") == std::string::npos) result.append(".0");
            return result;
        }
    }

    inline void value::dump_to(std::string& out, const print_options& options, const unsigned level) const {
        switch (type_) {
            case t_null: out.append("null"); return;
            case t_boolean: out.append(std::get<bool>(value_) ? "true" : "false"); return;
            case t_number: out.append(std::to_string(std::get<std::int64_t>(value_))); return;
            case t_u_number: out.append(std::to_string(std::get<std::uint64_t>(value_))); return;
            case t_floating: out.append(detail::format_double(std::get<double>(value_))); return;
            case t_number_text: out.append(std::get<raw_number>(value_).text); return;
            case t_string:
                out.push_back('"');
                out.append(escape_string(std::get<std::string>(value_), options.ensure_ascii));
                out.push_back('"');
                return;
            case t_object:
                std::get<std::unique_ptr<object>>(value_)->dump_to(out, options, level);
                return;
            case t_array: {
                const auto& items = *std::get<std::unique_ptr<array>>(value_);
                out.push_back('[');
                if (items.empty()) {
                    out.push_back(']');
                    return;
                }
                for (std::size_t i = 0; i < items.size(); ++i) {
                    if (i != 0) out.push_back(',');
                    if (options.indent > 0) {
                        out.push_back('\n');
                        out.append(static_cast<std::size_t>(options.indent) * (level + 1), ' ');
                    }
                    items[i].dump_to(out, options, level + 1);
                }
                if (options.indent > 0) {
                    out.push_back('\n');
                    out.append(static_cast<std::size_t>(options.indent) * level, ' ');
                }
                out.push_back(']');
                return;
            }
        }
    }

    inline std::string value::dump(const print_options& options) const {
        std::string result;
        dump_to(result, options, 0);
        return result;
    }

    inline std::string value::dump(const unsigned indent, const key_order order, const bool ensure_ascii) const {
        return dump({indent, order, ensure_ascii});
    }

    inline void object::dump_to(std::string& out, const print_options& options, const unsigned level) const {
        std::vector<const value_type*> members;
        members.reserve(map_.size());
        if (options.order == key_order::insertion) {
            for (const auto& name : keys_) {
                const auto it = map_.find(name);
                if (it != map_.end()) members.push_back(&*it);
            }
            if (members.size() < map_.size()) {
                std::unordered_set<const value_type*> listed;
                listed.reserve(members.size());
                for (const auto* member : members) listed.insert(member);
                for (const auto& member : map_)
                    if (!listed.contains(&member)) members.push_back(&member);
            }
        } else {
            for (const auto& member : map_) members.push_back(&member);
            if (options.order == key_order::sorted)
                std::ranges::sort(members, [](const auto* a, const auto* b) { return a->first < b->first; });
        }

        out.push_back('{');
        if (members.empty()) {
            out.push_back('}');
            return;
        }
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (i != 0) out.push_back(',');
            if (options.indent > 0) {
                out.push_back('\n');
                out.append(static_cast<std::size_t>(options.indent) * (level + 1), ' ');
            }
            out.push_back('"');
            out.append(escape_string(members[i]->first, options.ensure_ascii));
            out.append("\":");
            if (options.indent > 0) out.push_back(' ');
            members[i]->second.dump_to(out, options, level + 1);
        }
        if (options.indent > 0) {
            out.push_back('\n');
            out.append(static_cast<std::size_t>(options.indent) * level, ' ');
        }
        out.push_back('}');
    }

    // ---------------------------------------------------------------- reading back into a container (J1)
    namespace detail {
        template <typename T>
        T read_map(const object& members) {
            using key = typename T::key_type;
            using mapped = typename T::mapped_type;
            T result;
            if constexpr (requires { result.reserve(std::size_t {}); }) result.reserve(members.size());
            for (const auto& [name, member] : members) {
                if constexpr (std::same_as<mapped, value>) result.emplace(key_from<key>(name), member);
                else result.emplace(key_from<key>(name), member.template as<mapped>());
            }
            return result;
        }

        template <typename T>
        bool map_is_readable(const object& members) {
            using key = typename T::key_type;
            using mapped = typename T::mapped_type;
            for (const auto& [name, member] : members) {
                if (!key_readable<key>(name)) return false;
                if constexpr (!std::same_as<mapped, value>)
                    if (!member.template is<mapped>()) return false;
            }
            return true;
        }

        template <typename T>
        T read_sequence(const array& items) {
            using type = std::remove_cvref_t<T>;
            using element = std::remove_cvref_t<std::ranges::range_value_t<T>>;
            T result;
            if constexpr (std_array_traits<type>::value) {
                if (items.size() != std_array_traits<type>::size)
                    throw error_type("an array of " + std::to_string(std_array_traits<type>::size),
                        "an array of " + std::to_string(items.size()));
                std::size_t index = 0;
                for (const auto& item : items) {
                    if constexpr (std::same_as<element, value>) result[index] = item;
                    else result[index] = item.template as<element>();
                    ++index;
                }
            } else {
                if constexpr (requires { result.reserve(std::size_t {}); }) result.reserve(items.size());
                for (const auto& item : items) {
                    if constexpr (std::same_as<element, value>) push_element(result, item);
                    else push_element(result, item.template as<element>());
                }
            }
            return result;
        }
    }

    // JSON Merge Patch (RFC 7396)
    inline void value::merge(const value& patch) {
        if (std::addressof(patch) == this) return;
        if (!patch.is_object()) {
            *this = patch;
            return;
        }
        // The patch may be a value inside this tree: an independent copy keeps the iteration valid while this tree
        // is changed. The cost is the size of the patch, not of the whole document.
        const value snapshot(patch);
        detail::merge_patch(*this, snapshot);
    }

    inline object& value::object_ref() const {
        if (type_ != t_object) throw error_type("object", detail::type_name(type_));
        return *std::get<std::unique_ptr<object>>(value_);
    }

    inline const object& value::as_object() const & { return object_ref(); }
    inline object& value::as_object() & { return object_ref(); }
    inline object value::as_object() && { return std::move(object_ref()); }

    inline value::operator object() const { return object_ref(); }

    inline value value::empty_object() {
        return value(std::make_unique<object>());       // not {}: braces would make an array with the object in it
    }

    inline value::size_type value::size() const {
        if (type_ == t_object) return object_ref().size();
        return array_ref().size();
    }

    inline bool value::empty() const { return size() == 0; }

    inline void value::clear() {
        if (type_ == t_object) object_ref().clear();
        else array_ref().clear();
    }

    inline value* value::find(const std::string_view key) {
        return type_ == t_object ? object_ref().find_value(key) : nullptr;
    }

    inline const value* value::find(const std::string_view key) const {
        return type_ == t_object ? object_ref().find_value(key) : nullptr;
    }

    inline bool value::contains(const std::string_view key) const { return find(key) != nullptr; }

    inline value& value::at(const std::string_view key) {
        auto* member = object_ref().find_value(key);
        if (!member) throw error_no_key(std::string(key), {});
        return *member;
    }

    inline const value& value::at(const std::string_view key) const {
        const auto* member = object_ref().find_value(key);
        if (!member) throw error_no_key(std::string(key), {});
        return *member;
    }

    inline value& value::operator[](const std::string_view key) {
        if (type_ == t_null) *this = empty_object();
        return object_ref()[std::string(key)];
    }

    inline const value& value::operator[](const std::string_view key) const { return at(key); }

    template <typename T>
    T value::get(const std::string_view key, T default_value) const {
        return object_ref().get<T>(key, std::move(default_value));
    }

    inline const value* value::find_path(const std::string_view path) const {
        std::vector<detail::path_step> steps;
        try {
            steps = detail::parse_path(path);
        } catch (const error_type&) {
            return nullptr;
        }
        if (steps.empty()) return nullptr;
        return detail::walk_path(this, steps, 0, path, false);
    }

    inline const value& value::at_path(const std::string_view path) const {
        const auto steps = detail::parse_path(path);
        if (steps.empty()) throw error_type("a non-empty path", "\"\"");
        return *detail::walk_path(this, steps, 0, path, true);
    }

    // The same path on a value that is not const: the walk itself only reads, so the const result is cast back
    inline value* value::find_path(const std::string_view path) {
        return const_cast<value*>(std::as_const(*this).find_path(path));
    }

    inline value& value::at_path(const std::string_view path) {
        return const_cast<value&>(std::as_const(*this).at_path(path));
    }

    inline const value* object::find_path(const std::string_view path) const {
        std::vector<detail::path_step> steps;
        try {
            steps = detail::parse_path(path);
        } catch (const error_type&) {
            return nullptr;
        }
        if (steps.empty() || steps[0].index) return nullptr;
        // The first step is a member of this object
        const auto* first = find_value(steps[0].key);
        if (!first) return nullptr;
        return detail::walk_path(first, steps, 1, path, false);
    }

    inline const value& object::at_path(const std::string_view path) const {
        const auto steps = detail::parse_path(path);
        if (steps.empty()) throw error_type("a non-empty path", "\"\"");
        if (steps[0].index) throw error_type("array", "object", std::string(path));
        const auto* first = find_value(steps[0].key);
        if (!first) throw error_no_key(steps[0].key, std::string(path));
        return *detail::walk_path(first, steps, 1, path, true);
    }

    inline value* object::find_path(const std::string_view path) {
        return const_cast<value*>(std::as_const(*this).find_path(path));
    }

    inline value& object::at_path(const std::string_view path) {
        return const_cast<value&>(std::as_const(*this).at_path(path));
    }

    inline bool value::operator==(const value& other) const {
        const bool integer = type_ == t_number || type_ == t_u_number;
        const bool other_integer = other.type_ == t_number || other.type_ == t_u_number;
        if (integer && other_integer) {
            if (type_ == other.type_) return value_ == other.value_;
            // The same integer may be kept in either kind
            const auto signed_value = type_ == t_number ? std::get<std::int64_t>(value_) : std::get<std::int64_t>(other.value_);
            const auto unsigned_value = type_ == t_u_number ? std::get<std::uint64_t>(value_) : std::get<std::uint64_t>(other.value_);
            return std::cmp_equal(signed_value, unsigned_value);
        }
        if (type_ == t_number_text || other.type_ == t_number_text) {
            const value& text_value = type_ == t_number_text ? *this : other;
            const value& other_value = type_ == t_number_text ? other : *this;
            const auto& text = std::get<raw_number>(text_value.value_).text;
            switch (other_value.type_) {
                case t_number_text:
                    return text == std::get<raw_number>(other_value.value_).text;
                case t_number: {
                    std::int64_t parsed {};
                    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
                    return ec == std::errc{} && ptr == text.data() + text.size()
                        && parsed == std::get<std::int64_t>(other_value.value_);
                }
                case t_u_number: {
                    std::uint64_t parsed {};
                    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
                    return ec == std::errc{} && ptr == text.data() + text.size()
                        && parsed == std::get<std::uint64_t>(other_value.value_);
                }
                case t_floating: {
                    double parsed = 0;
                    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
                    if (ec != std::errc{} || ptr != text.data() + text.size() || !std::isfinite(parsed))
                        return false;
                    return parsed == std::get<double>(other_value.value_);
                }
                default:
                    return false;
            }
        }
        if (type_ != other.type_) return false;
        switch (type_) {
            case t_null: return true;
            case t_boolean: return std::get<bool>(value_) == std::get<bool>(other.value_);
            case t_floating: return std::get<double>(value_) == std::get<double>(other.value_);
            case t_string: return std::get<std::string>(value_) == std::get<std::string>(other.value_);
            case t_array: return *std::get<std::unique_ptr<array>>(value_) == *std::get<std::unique_ptr<array>>(other.value_);
            case t_object: return *std::get<std::unique_ptr<object>>(value_) == *std::get<std::unique_ptr<object>>(other.value_);
            default: return false;
        }
    }

    template <typename T>
    std::pair<std::optional<T>, bool> value::try_get(const std::string_view key) const {
        if (type_ != t_object) return {std::nullopt, false};
        return object_ref().try_get<T>(key);
    }

    template <typename T>
    std::optional<T> value::try_get_or(const std::string_view key, T default_value) const {
        if (type_ != t_object) return std::optional<T>(std::move(default_value));
        return object_ref().try_get_or<T>(key, std::move(default_value));
    }

    // ---------------------------------------------------------------- the text of a value any JSON parser can read
    inline std::ostream& operator<<(std::ostream& out, const value& v) {
        return out << v.dump();
    }

    inline std::ostream& operator<<(std::ostream& out, const object& o) {
        return out << o.dump();
    }

    // J20: the text with the options; the one entry point to the printer (dump() has the same options)
    inline std::string to_string(const value& v, const print_options& options = {}) {
        return v.dump(options);
    }

    inline std::string to_string(const object& o, const print_options& options = {}) {
        return o.dump(options);
    }

#if defined(__cpp_lib_format)
#endif

    // ---------------------------------------------------------------- structures (J11)
    // A structure with its own to_json(value&, const T&) and from_json(const value&, T&) found by ADL
    template <typename T>
    value to_value(const T& source) {
        if constexpr (requires(value& target) { to_json(target, source); }) {
            value result;
            to_json(result, source);
            return result;
        } else if constexpr (std::is_constructible_v<value, const T&>) {
            return value(source);
        } else {
            static_assert(detail::always_false<T>, "to_value: neither value(const T&) nor to_json(value&, const T&) exists");
        }
    }

    template <typename T>
    T from_value(const value& source) {
        static_assert(detail::json_readable<T>, "from_value: from_json(const value&, T&) is not found");
        T result {};
        from_json(source, result);
        return result;
    }

    // The shorthand of an object: obj({{"a", 1}, {"b", std::vector<int>{2}}}) is {"a":1,"b":[2]}; without it a
    // nested object has to be written explicitly (a brace list is always an array)
    inline object obj(const std::initializer_list<std::pair<std::string, value>> members) {
        object result;
        for (const auto& [name, member] : members) result.insert_or_assign(name, member);
        return result;
    }

    // One member: json::obj({"a", 1})
    inline object obj(std::pair<std::string, value> member) {
        object result;
        result.insert_or_assign(member.first, std::move(member.second));
        return result;
    }

    // The text must be any JSON; on an error the stream gets failbit (no exception)
    inline std::istream& operator>>(std::istream& is, value& v) {
        try {
            v = parse_value(detail::read_source(is));
        } catch (const error&) {
            is.setstate(std::ios::failbit);
        }
        return is;
    }

    namespace literals {
        // R"({"a": 1})"_json
        inline value operator""_json(const char* text, const std::size_t size) {
            return parse_value(std::string_view(text, size));
        }
    }
}

#if defined(__cpp_lib_format)
// std::format("{}", json::value) and std::format("{:2}", json::value): the indent after ':' is honoured
template <typename T> struct json_formatter {
    ashprenger::json::print_options options_;

    // The specifier: digits are the indent, 'a' is ensure_ascii, 'i' is the insertion order of the keys;
    // any other character is std::format_error (J19)
    constexpr auto parse(std::format_parse_context& context) {
        auto it = context.begin();
        unsigned indent = 0;
        for (; it != context.end(); ++it) {
            const char c = *it;
            if (c == '}') break;
            if (c >= '0' && c <= '9') indent = indent * 10 + static_cast<unsigned>(c - '0');
            else if (c == 'a') options_.ensure_ascii = true;
            else if (c == 'i') options_.order = ashprenger::json::key_order::insertion;
            else throw std::format_error("unknown json format specifier");
        }
        options_.indent = indent;
        return it;
    }

    auto format(const T& v, std::format_context& context) const {
        return std::format_to(context.out(), "{}", v.dump(options_));
    }
};
#endif

#if defined(__cpp_lib_format)
template <> struct std::formatter<ashprenger::json::value> : json_formatter<ashprenger::json::value> {};
template <> struct std::formatter<ashprenger::json::object> : json_formatter<ashprenger::json::object> {};
#endif

// ---------------------------------------------------------------- the fields of a structure (J11)
#define ASHPRENGER_JSON_EXPAND(x) x
#define ASHPRENGER_JSON_STRINGIFY(x) #x
#define ASHPRENGER_JSON_TO_FIELD(j, s, field) (j)[ASHPRENGER_JSON_STRINGIFY(field)] = ::ashprenger::json::to_value((s).field);
#define ASHPRENGER_JSON_FROM_FIELD(j, s, field)                                                                                 \
    if (const auto* asp_json_member_ = (j).find(ASHPRENGER_JSON_STRINGIFY(field));                                               \
        asp_json_member_ && !asp_json_member_->is_null())                                                                        \
        (s).field = asp_json_member_->as<std::remove_cvref_t<decltype((s).field)>>();

#define ASHPRENGER_JSON_FE_1(m, j, s, a) m(j, s, a)
#define ASHPRENGER_JSON_FE_2(m, j, s, a, b) m(j, s, a) m(j, s, b)
#define ASHPRENGER_JSON_FE_3(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_2(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_FE_4(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_3(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_FE_5(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_4(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_FE_6(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_5(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_FE_7(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_6(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_FE_8(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_7(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_FE_9(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_8(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_FE_10(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_9(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_FE_11(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_10(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_FE_12(m, j, s, a, ...) m(j, s, a) ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_11(m, j, s, __VA_ARGS__))
#define ASHPRENGER_JSON_NARG(...) ASHPRENGER_JSON_NARG_(__VA_ARGS__, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1)
#define ASHPRENGER_JSON_NARG_(_1, _2, _3, _4, _5, _6, _7, _8, _9, _10, _11, _12, N, ...) N
#define ASHPRENGER_JSON_CONCAT(a, b) ASHPRENGER_JSON_CONCAT_(a, b)
#define ASHPRENGER_JSON_CONCAT_(a, b) a##b
#define ASHPRENGER_JSON_FE_BY_COUNT(n) ASHPRENGER_JSON_CONCAT(ASHPRENGER_JSON_FE_, n)
#define ASHPRENGER_JSON_FOR_EACH(m, j, s, ...)                                                                                  \
    ASHPRENGER_JSON_EXPAND(ASHPRENGER_JSON_FE_BY_COUNT(ASHPRENGER_JSON_NARG(__VA_ARGS__))(m, j, s, __VA_ARGS__))

// ASHPRENGER_JSON_FIELDS(config, host, port, tags) writes to_json and from_json for the named members of the structure
#define ASHPRENGER_JSON_FIELDS(TYPE, ...)                                                                                       \
    inline void to_json(::ashprenger::json::value& json_value, const TYPE& json_struct) {                                       \
        json_value = ::ashprenger::json::value::empty_object();                                                                  \
        ASHPRENGER_JSON_FOR_EACH(ASHPRENGER_JSON_TO_FIELD, json_value, json_struct, __VA_ARGS__)                                 \
    }                                                                                                                            \
    inline void from_json(const ::ashprenger::json::value& json_value, TYPE& json_struct) {                                      \
        ASHPRENGER_JSON_FOR_EACH(ASHPRENGER_JSON_FROM_FIELD, json_value, json_struct, __VA_ARGS__)                               \
    }

#endif //ASHPRENGER_JSON_HPP