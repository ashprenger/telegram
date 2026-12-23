// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// The tests of JSON. Without arguments: the unit tests. With a folder: the corpus of JSONTestSuite
// (https://github.com/nst/JSONTestSuite, test_parsing/): y_* must be read, n_* must be refused, i_* may be either,
// but nothing may crash. Returns 0 if everything has passed.

#include <ashprenger/json.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <format>
#include <list>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

namespace {
    using namespace ashprenger;
    int failures = 0;

    void check(const bool condition, const std::string& name) {
        if (!condition) {
            ++failures;
            std::cout << "FAIL  " << name << std::endl;
        }
    }

    template <typename E, typename F>
    void throws(F&& f, const std::string& name) {
        try {
            f();
            check(false, name + " (no exception)");
        } catch (const E&) {
        } catch (const std::exception& e) {
            check(false, name + " (another exception: " + e.what() + ")");
        }
    }

    void unit_tests() {
        // 3.1: a value that is not an array throws instead of terminating
        const json::value number(5);
        throws<json::error_type>([&] { (void)number.size(); }, "size() of a number");
        throws<json::error_type>([&] { (void)number.begin(); }, "begin() of a number");
        auto list = json::value::empty_array();
        list.push_back(1);
        list.emplace_back("two");
        check(list.size() == 2 && list[1].as_string() == "two", "array operations");
        check(json::value{1, 2} == json::value{1, 2} && !(json::value{1, 2} == json::value{1, 3}), "comparison of arrays");

        // 3.2: the shortest text that reads back the same
        check(json::value(0.1234567).as_string() == "0.1234567", "double 0.1234567");
        check(json::value(0.1).as_string() == "0.1", "double 0.1");
        check(json::value(1.0).as_string() == "1.0", "double 1.0 stays a double");
        check(json::value(1e300).as_string() == "1e+300", "double 1e300");
        for (const double d : {0.1, 1.0 / 3.0, 123456.789e-30, -2.5e300})
            check(json::parse_value(json::value(d).as_string()).as_float() == d, "round trip of a double");

        // 3.3: the constructors pick the expected type
        check(json::value("text").is_string(), "value(\"text\") is a string");
        check(json::value(std::string_view("v")).is_string(), "value(string_view) is a string");
        check(json::value(5).as_int() == 5 && json::value(5).is_number(), "value(5) is an integer");
        check(json::value(5u).is_u_number() && json::value(std::size_t {7}).as_uint() == 7, "unsigned integers");
        check(json::value(true).is_boolean() && json::value(nullptr).is_null(), "bool and null");
        check(json::value(5) == json::value(std::uint64_t {5}), "the same integer of two kinds is equal");

        // 3.4: depth, position, the top level, UTF-8
        throws<json::error_parsing>([] { (void)json::parse_value(std::string(100000, '[')); }, "deep nesting");
        json::parse_options shallow;
        shallow.max_depth = 2;
        throws<json::error_parsing>([&] { (void)json::parse_value("[[[1]]]", shallow); }, "max_depth");
        check(json::parse_value("[[1]]", shallow).is_array(), "max_depth allows the depth");
        try {
            (void)json::parse("{\n  \"a\": 1,\n  \"b\" 2\n}");
            check(false, "the position of an error");
        } catch (const json::error_parsing& e) {
            check(e.line() == 3 && e.column() == 7, "the position of an error: line 3, column 7");
        }
        check(json::parse_value("[1, 2]").size() == 2 && json::parse_value("\"s\"").is_string() && json::parse_value(" 7 ").as_int() == 7,
            "any value at the top");
        throws<json::error_parsing>([] { (void)json::parse("[1]"); }, "parse() wants an object");
        throws<json::error_parsing>([] { (void)json::parse_value("\"\xC3\x28\""); }, "invalid UTF-8");
        throws<json::error_parsing>([] { (void)json::parse_value("\"\xED\xA0\x80\""); }, "a surrogate in UTF-8");
        check(json::parse_value("\"\xD0\x9F\xF0\x9F\x98\x80\"").as_string() == "\xD0\x9F\xF0\x9F\x98\x80", "valid UTF-8");

        // 3.5: the order of the keys
        json::object o;
        o["b"] = 2;
        o["a"] = 1;
        o["c"] = 3;
        check(o.as_string() == R"({"a":1,"b":2,"c":3})", "sorted keys");

        // 3.6: the conveniences
        const auto doc = json::parse_value(R"({"a": {"b": [10, 20, {"c": "x"}]}, "n": null, "s": "t"})");
        check(doc.at_path("a.b[1]").as_int() == 20, "at_path with an index");
        check(doc.at_path("a.b[2].c").as_string() == "x", "at_path to a key");
        check(doc.find_path("a.x") == nullptr && doc.find_path("a.b[9]") == nullptr, "find_path of a missing member");
        throws<json::error_no_key>([&] { (void)doc.at_path("a.b[9]"); }, "at_path of a missing index");
        check(doc.get<std::string>("s", "-") == "t" && doc.get<std::string>("n", "-") == "-" && doc.get<int>("none", 4) == 4, "get with a default");
        throws<json::error_type>([&] { (void)doc.get<int>("s", 0); }, "get of another type");
        check(doc["a"]["b"][0].as_int() == 10 && doc.contains("s") && !doc.contains("x"), "operator[] and contains");
        json::value built;
        built["x"]["y"] = "z";
        check(built.at_path("x.y").as_string() == "z", "operator[] makes objects");
        const auto& ref = doc.as_object();
        check(&ref == &doc.as_object(), "as_object() does not copy");
        auto movable = json::parse_value(R"({"k": [1, 2, 3]})");
        const json::array moved = std::move(movable.at("k")).as_array();
        check(moved.size() == 3, "as_array() moves from a temporary");
        check(json::parse(R"({"a":{"b":1}})").at_path("a.b").as_int() == 1, "object::at_path");
    }

    void container_tests() {
        check(json::value(std::vector<int>{1, 2, 3}).as_string() == "[1,2,3]", "value from a vector");
        check(json::value(std::set<std::string>{"b", "a"}).as_string() == R"(["a","b"])", "value from a set");
        check(json::value(std::vector<std::vector<double>>{{1.5}, {}}).as_string() == "[[1.5],[]]", "value from nested vectors");
        check(json::value(std::vector<bool>{true, false}).as_string() == "[true,false]", "value from vector<bool>");
        check(json::value(std::map<std::string, int>{{"a", 1}}).as_string() == R"({"a":1})", "value from a map");
        check(json::value(std::map<int, std::string>{{7, "x"}}).as_string() == R"({"7":"x"})", "integer keys");
        json::object o(std::map<std::string_view, std::list<int>>{{"l", {1, 2}}});
        o["tags"] = std::vector<std::string>{"x"};
        o.insert_or_assign("m", std::unordered_map<std::string, bool>{{"k", true}});
        check(o.as_string() == R"({"l":[1,2],"m":{"k":true},"tags":["x"]})", "containers in an object");
        std::vector<std::string> moved {"long text that is not in the small buffer"};
        const json::value from_temporary(std::move(moved));
        check(from_temporary[0].as_string().size() == 41, "value from a temporary container");
        check(json::value("text").is_string() && json::value(std::string_view("v")).is_string(), "strings stay strings");
    }

    // J1: a value back into a container
    void conversion_tests() {
        const auto doc = json::parse_value(
            R"({"tags": ["a", "b"], "ports": {"imap": 993, "smtp": 587}, "n": 5, "f": 1.5, "deep": [[1], [2, 3]]})");
        const auto tags = doc.at("tags").as<std::vector<std::string>>();
        check(tags == std::vector<std::string>{"a", "b"}, "as<vector<string>>");
        const auto ports = doc.at("ports").as<std::map<std::string, int>>();
        check(ports.at("imap") == 993 && ports.size() == 2, "as<map>");
        const auto unordered = doc.at("ports").as<std::unordered_map<std::string, int>>();
        check(unordered.at("smtp") == 587, "as<unordered_map>");
        const auto deep = doc.at("deep").as<std::vector<std::vector<int>>>();
        check(deep.size() == 2 && deep[1][1] == 3, "nested containers");
        const auto unique = doc.at("tags").as<std::set<std::string>>();
        check(unique.contains("b"), "as<set>");
        check(doc.at("n").as<std::optional<int>>() == 5, "as<optional>");
        check(json::parse_value("null").as<std::optional<int>>() == std::nullopt, "null as an empty optional");
        const auto pair = json::parse_value("[1, \"x\"]").as<std::pair<int, std::string>>();
        check(pair.second == "x", "as<pair>");
        const auto tuple = json::parse_value("[1, 2, 3]").as<std::tuple<int, int, int>>();
        check(std::get<2>(tuple) == 3, "as<tuple>");
        enum class mode { off, on };
        check(json::parse_value("1").as<mode>() == mode::on, "as<enum>");
        check(json::parse_value("\"/tmp/x\"").as<std::filesystem::path>() == "/tmp/x", "as<path>");
        check(doc.get<std::vector<std::string>>("tags", {}).size() == 2, "get<vector>(key, default)");
        check(doc.get<std::vector<std::string>>("none", {}).empty(), "get<vector> with a default");
        check(doc.at("tags").is<std::vector<std::string>>() && !doc.at("ports").is<std::vector<int>>(), "is<vector>");
        throws<json::error_type>([&] { (void)doc.at("ports").as<std::vector<int>>(); }, "as<vector> of an object");
        throws<json::error_type>([&] { (void)doc.at("tags").as<std::map<std::string, int>>(); }, "as<map> of an array");
        throws<json::error_type>([] { (void)json::parse_value("[1, 2]").as<std::tuple<int, int, int>>(); }, "as<tuple> of a wrong size");
        json::object named;
        named["name"] = "x";
        check(named.find_value(std::string_view("name"))->as_string() == "x", "a lookup by string_view");
    }

    // J2: the value that may be missing or of another type
    void default_tests() {
        const auto doc = json::parse_value(R"({"port": "587", "a": [10, "x"], "n": null})");
        check(doc.at("a").try_at<int>(0) == 10 && doc.at("a").try_at<int>(1) == std::nullopt, "try_at");
        check(doc.at("a").try_at<int>(9) == std::nullopt, "try_at out of the array");
        check(doc.value_or("port", 465) == 465, "value_or");
        check(doc.value_or("a[0]", 0) == 10, "value_or by a path");
        check(doc.value_or("a[9]", -1) == -1, "value_or of a missing path");
        check(json::parse_value("5").try_as<std::string>() == std::nullopt, "try_as of another type");
        check(doc.at("a").get(0, -1) == 10 && doc.at("a").get(2, -1) == -1, "get(index, default)");
        throws<json::error_type>([&] { (void)doc.at("a").get(1, -1); }, "get(index) of another type");
        throws<json::error_type>([&] { (void)doc.get(0, -1); }, "get(index) of a non-array");

        const auto [found, mismatch] = doc.try_get<std::string>("port");
        check(found == "587" && !mismatch, "try_get: found");
        const auto [wrong, mismatch_wrong] = doc.try_get<int>("port");
        check(!wrong && mismatch_wrong, "try_get: another type");
        const auto [missing, mismatch_missing] = doc.try_get<int>("missing");
        check(!missing && !mismatch_missing, "try_get: no key");
        const auto [null_value, mismatch_null] = doc.try_get<int>("n");
        check(!null_value && mismatch_null, "try_get: null is another type");
        const auto [not_object, mismatch_not_object] = json::parse_value("5").try_get<int>("port");
        check(!not_object && !mismatch_not_object, "try_get: not an object");
        check(doc.try_get_or<int>("port", 465) == std::nullopt, "try_get_or: another type");
        check(doc.try_get_or<int>("missing", 465) == 465, "try_get_or: no key");
        check(doc.try_get_or<std::string>("port", "465") == "587", "try_get_or: found");
        check(doc.try_get_or<int>("n", 465) == std::nullopt, "try_get_or: null is another type");
        json::object members;
        members["x"] = 1;
        check(members.try_get<std::string>("x").second, "object::try_get");
        check(members.try_get_or<int>("y", 7) == 7, "object::try_get_or");
    }

    // J5 and J6: one family of the errors, the texts with the types and the path
    void error_tests() {
        const auto array = json::parse_value("[1, 2]");
        try {
            (void)array.at(3);
            check(false, "at(3) of an array of 2 (no exception)");
        } catch (const json::error_index& e) {
            check(e.index() == 3 && e.size() == 2, "error_index: the index and the size");
            check(std::string(e.what()) == "index 3 of an array of 2", "the text of error_index");
        }
        throws<json::error_no_key>([&] { (void)array.at(3); }, "error_index is an error_no_key");
        throws<json::error>([&] { (void)array.at(3); }, "error_index is a json::error");
        throws<json::error_type>([] { (void)json::parse_value("5").at(0); }, "at(0) of a number");
        try {
            (void)json::parse_value("5").as<std::string>();
            check(false, "as<string> of a number (no exception)");
        } catch (const json::error_type& e) {
            check(std::string(e.what()) == "Expected: string, got: integer.", "the message names the types");
        }
        try {
            (void)json::parse_value(R"({"a": 5})").at_path("a.b");
            check(false, "at_path through a number (no exception)");
        } catch (const json::error_type& e) {
            check(std::string(e.what()).find("at \"a.b\"") != std::string::npos, "the path in the message");
        }
        try {
            (void)json::parse_value(R"({"a": [1]})").at_path("a.b");
            check(false, "at_path by a key of an array (no exception)");
        } catch (const json::error_type& e) {
            check(std::string(e.what()).find("Expected: object") != std::string::npos, "the expected type in the message");
        }
        try {
            (void)json::parse_value(R"({"a": 1})").at("b");
            check(false, "at() of a missing key (no exception)");
        } catch (const json::error_no_key& e) {
            check(e.key() == "b", "error_no_key::key()");
        }
    }

    // J7: the streams do not throw at the caller: a bad text is a failbit
    void stream_tests() {
        std::istringstream good(R"({"a": 1})");
        json::object object;
        good >> object;
        check(static_cast<bool>(good) && object.get<int>("a", 0) == 1, "operator>> of an object");

        std::istringstream bad("{oops}");
        json::object broken;
        bad >> broken;
        check(bad.fail(), "operator>> sets failbit");

        std::istringstream values("[1, 2]");
        json::value value;
        values >> value;
        check(static_cast<bool>(values) && value.size() == 2, "operator>> of a value");

        std::istringstream text("\"s\"");
        text >> value;
        check(static_cast<bool>(text) && value.as_string() == "s", "operator>> of a string");

        std::istringstream wrong("nope");
        wrong >> value;
        check(wrong.fail(), "operator>> of bad JSON");

        std::istringstream document(R"({"n": 5})");
        json::value parsed;
        document >> parsed;
        check(parsed.get<int>("n", 0) == 5, "a value reads an object");
    }

    // J8: the options of the parser and a file
    void options_tests() {
        json::parse_options lenient;
        lenient.allow_comments = true;
        lenient.allow_trailing_commas = true;
        const auto doc = json::parse("{ \"a\": 1, // one\n /* two */ \"b\": [1, 2,], }", lenient);
        check(doc.get<int>("a", 0) == 1 && doc.at("b").size() == 2, "comments and trailing commas");
        throws<json::error_parsing>([] { (void)json::parse(R"({"a": 1,})"); }, "a trailing comma without the option");
        throws<json::error_parsing>([] { (void)json::parse("{ /* c */ }"); }, "a comment without the option");
        throws<json::error_parsing>([] { (void)json::parse("{ /* c "); }, "a comment that is not closed");

        json::parse_options first;
        first.duplicate_key = json::duplicate_keys::first;
        check(json::parse(R"({"a": 1, "a": 2})", first).get<int>("a", 0) == 1, "the first duplicate key");
        check(json::parse(R"({"a": 1, "a": 2})").get<int>("a", 0) == 2, "the last duplicate key");
        json::parse_options strict;
        strict.duplicate_key = json::duplicate_keys::error;
        throws<json::error_parsing>([&] { (void)json::parse(R"({"a": 1, "a": 2})", strict); }, "a duplicate key is an error");

        json::parse_options small;
        small.max_size = 3;
        throws<json::error_parsing>([&] { (void)json::parse_value("[1, 2, 3, 4]", small); }, "max_size");
        check(json::parse_value("[1, 2]", small).size() == 2, "max_size allows the document");

        json::parse_options short_strings;
        short_strings.max_string_size = 2;
        throws<json::error_parsing>([&] { (void)json::parse_value("\"abc\"", short_strings); }, "max_string_size");
        check(json::parse_value("\"ab\"", short_strings).as_string() == "ab", "max_string_size allows the text");

        const auto path = std::filesystem::temp_directory_path() / "ashprenger_json_test.json";
        {
            std::ofstream file(path);
            file << R"({"from": "file"})";
        }
        check(json::parse_file(path).get<std::string>("from", "") == "file", "parse_file");
        check(json::parse_value_file(path).get<std::string>("from", "") == "file", "parse_value_file");
        std::filesystem::remove(path);
        throws<json::error>([] { (void)json::parse_file("/nonexistent/ashprenger.json"); }, "a missing file");
    }

    // J4, J9, J10: the text of a value
    void printing_tests() {
        json::object order;
        order["b"] = 2;
        order["a"] = 1;
        order["c"] = 3;
        check(order.dump() == R"({"a":1,"b":2,"c":3})", "dump sorts the keys");
        check(order.dump({0, json::key_order::insertion}) == R"({"b":2,"a":1,"c":3})", "the insertion order");
        check(order.dump({0, json::key_order::unordered}).size() == order.dump().size(), "the order of the hash table");
        order.erase("a");
        order["a"] = 10;
        check(order.dump({0, json::key_order::insertion}) == R"({"b":2,"c":3,"a":10})", "a key added again is last");
        check(order.key_list().size() == 3, "key_list()");

        check(json::value("text").dump() == "\"text\"", "dump of a string is JSON");
        check(json::value("text").as_string() == "text", "as_string of a string is the text");

        const auto doc = json::parse_value(R"({"a": [1, {"b": 2}], "c": []})");
        check(doc.dump(2) == "{\n  \"a\": [\n    1,\n    {\n      \"b\": 2\n    }\n  ],\n  \"c\": []\n}",
            "the shape of a pretty printed document");

        check(json::value("\xD0\x9F").dump({0, json::key_order::sorted, true}) == "\"\\u041f\"", "ensure_ascii");
        check(json::value("\xF0\x9F\x98\x80").dump({0, json::key_order::sorted, true}) == "\"\\ud83d\\ude00\"",
            "ensure_ascii of a character above U+FFFF");
        check(json::value("\xD0\x9F").dump() == "\"\xD0\x9F\"", "UTF-8 without ensure_ascii");

        std::ostringstream out;
        out << json::value {1, 2};
        check(out.str() == "[1,2]", "operator<< of a value");
        std::ostringstream object_out;
        object_out << order;
        check(object_out.str() == R"({"a":10,"b":2,"c":3})", "operator<< of an object");
        check(json::parse_value(order.dump()) == json::value(order), "the text is read back");
#if defined(__cpp_lib_format)
        check(std::format("{}", json::value {1, 2}) == "[1,2]", "std::format of a value");
        check(std::format("{:2}", json::obj({"a", 1})) == "{\n  \"a\": 1\n}", "std::format with an indent");
#endif
    }

    // J3, J13, J15: writing by a path, the conviences of building
    void building_tests() {
        json::value config = json::value::empty_object();
        config["smtp"] = json::value::empty_object();
        config.set_path("smtp.port", 587);
        config.set_path("smtp.host", "localhost");
        check(config.at_path("smtp.host").as_string() == "localhost", "set_path");
        throws<json::error_no_key>([&] { config.set_path("nope.deep", 1); }, "set_path needs the intermediate objects");

        config["list"] = json::value::empty_array();
        throws<json::error_index>([&] { config.set_path("list[3]", 1); }, "set_path by an index of no array");
        config.set_path("list[0]", 1);
        check(config.at("list").at(0).as_int() == 1, "set_path appends to the end of an array");

        config.emplace_path("imap.tls")["version"] = "1.3";
        check(config.at_path("imap.tls.version").as_string() == "1.3", "emplace_path creates the objects");
        config.emplace_path("imap.ports[0]", 993);
        check(config.at_path("imap.ports[0]").as_int() == 993, "emplace_path creates an array");

        config.at_path("smtp.port") = 465;
        check(config.at_path("smtp.port").as_int() == 465, "at_path on a value that is not const");
        check(config.find_path("smtp.port") != nullptr && config.find_path("smtp.none") == nullptr, "find_path on a value");

        json::value list;
        list.push(1, "two", true);
        check(list.dump() == R"([1,"two",true])", "push");
        check(list.items().size() == 3, "items()");

        auto settings = json::parse_value(R"({"a": 1, "b": {"c": 2, "d": 3}})");
        settings.merge(json::parse_value(R"({"b": {"c": 20, "d": null}, "e": 5})"));
        check(settings.get<int>("a", 0) == 1 && settings.at_path("b.c").as_int() == 20 && !settings.at("b").contains("d")
                && settings.get<int>("e", 0) == 5,
            "merge (RFC 7396)");

        const auto pointer = json::parse_value(R"({"a/b": {"~x": [1, 2]}})");
        check(pointer.at_pointer("/a~1b/~0x/1").as_int() == 2, "JSON Pointer");
        check(pointer.find_pointer("/a~1b/none") == nullptr && pointer.find_pointer("") != nullptr, "find_pointer");
        throws<json::error_type>([] { (void)json::parse_value("{}").at_pointer("a"); }, "a pointer without '/'");

        using namespace json::literals;
        check(R"({"a": [1, 2]})"_json.at("a").size() == 2, "the _json literal");

        check(json::obj({{"a", 1}, {"b", std::vector<int> {2}}}).dump() == R"({"a":1,"b":[2]})", "json::obj");
        check(json::obj({"one", 1}).dump() == R"({"one":1})", "json::obj of one member");
        check(config.members().size() == config.size(), "members()");

        json::object built;
        built.set("a", 1).set("b", std::vector<int> {2, 3});
        check(built.dump() == R"({"a":1,"b":[2,3]})", "set chaining");
    }

    // J11: a structure of the user with to_json and from_json
    struct server_config {
        std::string host;
        int port {0};
        std::vector<std::string> tags;

        bool operator==(const server_config&) const = default;
    };

    ASHPRENGER_JSON_FIELDS(server_config, host, port, tags)

    void structure_tests() {
        const server_config config{"localhost", 587, {"a", "b"}};
        const json::value written = json::to_value(config);
        check(written.dump() == R"({"host":"localhost","port":587,"tags":["a","b"]})", "to_value of a structure");

        const auto read = json::parse_value(R"({"host": "imap.example", "port": 993, "tags": ["x"], "other": 1})").as<server_config>();
        check(read.host == "imap.example" && read.port == 993 && read.tags.size() == 1, "as<T> of a structure");

        const auto partial = json::from_value<server_config>(json::parse_value(R"({"port": 143})"));
        check(partial.port == 143 && partial.host.empty(), "from_value: what is absent stays as it was");
        check(written.as<server_config>() == config, "a round trip of a structure");
    }

    int run_suite(const std::filesystem::path& folder) {
        int passed = 0, failed = 0, either = 0;
        for (const auto& entry : std::filesystem::directory_iterator(folder)) {
            const auto name = entry.path().filename().string();
            if (entry.path().extension() != ".json") continue;
            std::ifstream file(entry.path(), std::ios::binary);
            std::stringstream text;
            text << file.rdbuf();
            bool accepted = true;
            try {
                (void)json::parse_value(text.str());
            } catch (const json::error_parsing&) {
                accepted = false;
            }
            if (name.starts_with("i_")) {
                ++either;
                continue;
            }
            const bool expected = name.starts_with("y_");
            if (accepted == expected) ++passed;
            else {
                ++failed;
                std::cout << "FAIL  " << name << (expected ? " is refused" : " is accepted") << std::endl;
            }
        }
        std::cout << passed << " passed, " << failed << " failed, " << either << " implementation-defined (no crash)" << std::endl;
        return failed == 0 ? 0 : 1;
    }
}

enum class color { red, green, blue };

namespace ashprenger::json {
    template <> struct enum_names<color> {
        static constexpr std::array entries {std::pair{color::red, "red"}, std::pair{color::green, "green"}, std::pair{color::blue, "blue"}};
    };
}

namespace {
    // J14: the SAX parser reports the events in the order of the text and builds no tree
    struct sax_recorder : json::sax_handler {
        std::vector<std::string> events;
        std::size_t numbers {0};
        std::size_t strings {0};

        void on_null() override { events.emplace_back("null"); }
        void on_boolean(const bool value) override { events.push_back(value ? "true" : "false"); }
        void on_number(const std::string_view text) override {
            ++numbers;
            events.push_back("number:" + std::string(text));
        }
        void on_string(const std::string_view text) override {
            ++strings;
            events.push_back("string:" + std::string(text));
        }
        void on_object_begin() override { events.emplace_back("{"); }
        void on_object_end() override { events.emplace_back("}"); }
        void on_key(const std::string_view key) override { events.push_back("key:" + std::string(key)); }
        void on_array_begin() override { events.emplace_back("["); }
        void on_array_end() override { events.emplace_back("]"); }
    };

    // J14, J16-J20
    void revision_tests() {
        // J16: every mutator keeps key_list() and the insertion order
        json::object o;
        o["a"] = 1;
        o.insert(json::object::value_type {"b", 2});
        o.emplace("c", 3);
        o.emplace_hint(o.end(), "d", 4);
        o.try_emplace("e", 5);
        o.insert_or_assign("f", 6);
        o.insert(std::pair<std::string, int> {"g", 7});
        o["h"] = 8;
        check(o.key_list() == std::vector<std::string> {"a", "b", "c", "d", "e", "f", "g", "h"}, "J16: all the insert methods keep the order");
        o.erase("a");
        o["a"] = 10;
        check(o.key_list() == std::vector<std::string> {"b", "c", "d", "e", "f", "g", "h", "a"}, "J16: erase + operator[] moves the key to the end");
        auto node = o.extract("b");
        check(o.key_list() == std::vector<std::string> {"c", "d", "e", "f", "g", "h", "a"}, "J16: extract removes the key");
        o.insert(std::move(node));
        check(o.key_list().back() == "b", "J16: inserting a node adds the key at the end");
        o.insert(std::initializer_list<json::object::value_type> {{"z", 9}});
        check(o.key_list().back() == "z", "J16: insert of an initializer list");
        o.clear();
        check(o.key_list().empty(), "J16: clear");

        json::object erased;
        erased["a"] = 1;
        erased["b"] = 2;
        const auto erased_count = erase_if(erased, [](const auto& member) { return member.first == "a"; });
        check(erased_count == 1 && erased.size() == 1 && erased.key_list() == std::vector<std::string> {"b"},
            "J16: erase_if keeps key_list() in sync");
        erased["a"] = 3;
        check(erased.key_list() == std::vector<std::string> {"b", "a"},
            "J16: a key reinserted after erase_if moves to the end");

        json::object first;
        first["p"] = 1;
        first["q"] = 2;
        json::object second;
        second["r"] = 3;
        swap(first, second);
        check(first.key_list() == std::vector<std::string> {"r"} && second.key_list() == std::vector<std::string> {"p", "q"}, "J16: swap keeps the order");
        check(second.dump({0, json::key_order::insertion}) == R"({"p":1,"q":2})", "J16: insertion order after swap");

        json::object target;
        target["a"] = 1;
        json::object source;
        source["a"] = 20;
        source["b"] = 2;
        source["c"] = 3;
        target.merge(source);
        check(target.key_list() == std::vector<std::string> {"a", "b", "c"}, "J16: merge appends the new keys in order");
        check(target.dump({0, json::key_order::insertion}) == R"({"a":1,"b":2,"c":3})", "J16: insertion order after merge");
        check(source.key_list() == std::vector<std::string> {"a"}, "J16: merge leaves the duplicate key in the source");

        const auto parsed = json::parse(R"({"z": 1, "m": 2, "a": 3})");
        check(parsed.key_list() == std::vector<std::string> {"z", "m", "a"}, "J16: the parser keeps the order of the text");
        check(parsed.dump({0, json::key_order::insertion}) == R"({"z":1,"m":2,"a":3})", "J16: parser insertion order");

        // J17: the limits for an untrusted text
        const auto untrusted = json::parse_options::untrusted();
        check(untrusted.max_depth == 64 && untrusted.max_size > 0 && untrusted.max_string_size == 1024 * 1024
            && untrusted.duplicate_key == json::duplicate_keys::error, "J17: parse_options::untrusted()");
        throws<json::error_parsing>([] { (void)json::parse_value(std::string(70, '['), json::parse_options::untrusted()); }, "J17: depth limit");
        throws<json::error_parsing>([] { (void)json::parse_value("\"" + std::string(1024 * 1024 + 1, 'a') + "\"", json::parse_options::untrusted()); }, "J17: string limit");
        throws<json::error_parsing>([] { (void)json::parse_value(R"({"a":1,"a":2})", json::parse_options::untrusted()); }, "J17: duplicate key");
        json::parse_options tiny;
        tiny.max_size = 2;
        throws<json::error_parsing>([&] { (void)json::parse_value("[1,2,3]", tiny); }, "J17: max_size");
        json::parse_options key_limit;
        key_limit.max_size = 4;
        key_limit.duplicate_key = json::duplicate_keys::error;
        throws<json::error_parsing>([&] { (void)json::parse_value(R"({"a":1,"b":2})", key_limit); },
            "J17: keys are charged to max_size in the DOM parser");
        key_limit.max_size = 5;
        json::parse_value(R"({"a":1,"b":2})", key_limit);
        throws<json::error_parsing>([] {
            json::parse_options options;
            options.max_string_size = 5;
            (void)json::parse_value("\"\\u0041\\u0041\\u0041\\u0041\\u0041\\u0041\"", options);
        }, "J17: max_string_size counts escaped characters");

        // J18: chrono ISO 8601 and the names of an enum
        using namespace std::chrono;
        const auto text = json::parse_value("\"2026-12-14T10:20:30Z\"");
        const auto seconds_point = text.as<sys_seconds>();
        check(json::value(seconds_point).as_string() == "2026-12-14T10:20:30Z", "J18: sys_seconds round trip");
        const auto with_fraction = json::parse_value("\"2026-12-14T10:20:30.25Z\"").as<sys_time<milliseconds>>();
        check(with_fraction.time_since_epoch().count() % 1000 == 250 && json::value(with_fraction).as_string() == "2026-12-14T10:20:30.25Z", "J18: milliseconds");
        const auto shifted = json::parse_value("\"2026-12-14T12:20:30+02:00\"").as<sys_seconds>();
        check(shifted == seconds_point, "J18: the time zone offset");
        check(!json::parse_value("\"not a date\"").is<sys_seconds>() && text.is<sys_seconds>(), "J18: is<sys_seconds>()");
        throws<json::error_type>([] { (void)json::parse_value("\"2026-99-99T00:00:00Z\"").as<sys_seconds>(); }, "J18: an invalid date");
        check(!json::parse_value("\"2026-02-31T00:00:00Z\"").is<sys_seconds>(), "J18: February has no 31st day");
        check(!json::parse_value("\"2025-02-29T00:00:00Z\"").is<sys_seconds>()
            && json::parse_value("\"2024-02-29T00:00:00Z\"").is<sys_seconds>(), "J18: the leap year");
        check(json::value(sys_seconds {seconds {-3600}}).as_string() == "1969-12-31T23:00:00Z",
            "J18: a time before the epoch");
        check(json::parse_value("\"9999-12-31T23:59:59Z\"").as<sys_seconds>().time_since_epoch().count() == 253402300799LL,
            "J18: a far future date");
        check(json::parse_value("\"1600-01-01T00:00:00Z\"").as<sys_seconds>().time_since_epoch().count() == -11676096000LL,
            "J18: a far past date");
        check(json::parse_value("\"1969-12-31T23:59:59.25Z\"").as<sys_time<milliseconds>>().time_since_epoch().count() == -750,
            "J18: a fractional time before the epoch");
        throws<json::error_type>([] {
            (void)json::value(sys_days {year {10000} / January / 1});
        }, "J18: a year outside 0000-9999 is refused");

        check(json::value(color::green).as_string() == "green", "J18: enum prints as its name");
        check(json::value("blue").as<color>() == color::blue, "J18: enum from its name");
        check(json::value(2).as<color>() == color::blue, "J18: enum from its number");
        check(!json::value("nope").is<color>() && json::value(1).is<color>() && json::value("red").is<color>(), "J18: is<enum>");
        check(json::value(json::raw_number {"2"}).is<color>()
            && json::value(json::raw_number {"2"}).as<color>() == color::blue, "J18: is<enum> of a number text");
        throws<json::error_type>([] { (void)json::value("nope").as<color>(); }, "J18: an unknown enum name");
        check(json::to_value(color::red).dump() == "\"red\"", "J18: to_value of an enum");

        // J19: the specifier of std::format
#if defined(__cpp_lib_format)
        const auto formatted = std::format("{:2ai}", json::obj({{"b", "\xD0\x9F"}, {"a", 1}}));
        check(formatted.find("\"b\"") < formatted.find("\"a\"") && formatted.find("\\u") != std::string::npos
            && formatted.starts_with("{\n  "), "J19: the specifier 2ai");
        auto bad_spec_value = json::value {1};
        throws<std::format_error>([&] { (void)std::vformat("{:2x}", std::make_format_args(bad_spec_value)); }, "J19: an unknown specifier");
#endif

        // J20: to_string with the options
        check(json::to_string(json::obj({{"b", 2}, {"a", 1}}), {0, json::key_order::insertion}) == R"({"b":2,"a":1})", "J20: to_string of an object");
        check(json::to_string(json::value {1, 2}) == "[1,2]", "J20: to_string of a value");

        // J14: the text of a number bigger than 64 bits
        json::parse_options big;
        big.keep_number_text = true;
        const auto huge = json::parse_value("123456789012345678901234567890", big);
        check(huge.is_number_text() && huge.number_text() == "123456789012345678901234567890", "J14: keep_number_text");
        check(huge.dump() == "123456789012345678901234567890", "J14: the text is printed as it was");
        check(json::parse_value(huge.dump(), big).number_text() == huge.number_text(), "J14: a round trip of the text");
        check(huge.as_float() > 1e29, "J14: as_float of the text");
        throws<json::error_type>([&] { (void)huge.as<int>(); }, "J14: the big number does not fit into int");
        check(json::parse_value("123456789012345678901234567890").is_floating(), "J14: without the option it is a double");
        check(huge != json::parse_value("123456789012345678901234567891", big), "J14: two different big integers are not equal");
        check(json::value(json::raw_number {"5"}) == json::value(5)
            && json::value(json::raw_number {"5"}) == json::value(std::uint64_t {5})
            && json::value(json::raw_number {"5"}) != json::value(6), "J14: a number text is compared as an integer");
        try {
            (void)json::value(json::raw_number {"abc"}).as_float();
            check(false, "J14: an invalid number text throws");
        } catch (const json::error_type& e) {
            check(std::string_view(e.what()).find("\"abc\"") != std::string_view::npos,
                "J14: the error names the value in quotes");
        }
        check(json::value(json::raw_number {"1e-400"}).as_float() == 0.0
            && json::value(json::raw_number {"-1e-400"}).as_float() == 0.0,
            "J14: an underflowing number text is zero");
        check(json::value(json::raw_number {"1e400"}).as_float() == std::numeric_limits<double>::max(),
            "J14: an overflowing number text is the maximum double");
        check(json::value(json::raw_number {std::string(401, '9')})
            != json::value(std::numeric_limits<double>::max()),
            "J14: an overflowing number text is not equal to DBL_MAX");
        check(json::parse_value("0." + std::string(400, '0') + "1").as_float() == 0.0
            && json::parse_value("-0." + std::string(400, '0') + "1").as_float() == 0.0,
            "J14: an underflowing decimal without an exponent is zero");
        throws<json::error_type>([] { (void)json::value(json::raw_number {"1e400abc"}).as_float(); },
            "J14: trailing text in a number text is refused");
        check(!json::value(json::raw_number {"1e400abc"}).is<double>(),
            "J14: is<double> refuses trailing text");
        check(!json::value(json::raw_number {"abc"}).is<double>()
            && json::value(json::raw_number {"1e-400"}).is<double>(),
            "J14: is<double> of a number text matches the conversion");

        // J14: the SAX parser from a string_view and from a stream
        {
            sax_recorder recorder;
            json::parse_sax(R"({"a":[1,true,null,"x"],"b":{"c":-2.5e+10}})" , recorder);
            const std::vector<std::string> expected {
                "{", "key:a", "[", "number:1", "true", "null", "string:x", "]", "key:b", "{", "key:c", "number:-2.5e+10", "}", "}"
            };
            check(recorder.events == expected, "J14 SAX: the events of a document");
            check(recorder.numbers == 2 && recorder.strings == 1, "J14 SAX: the counters");
        }
        {
            sax_recorder recorder;
            json::parse_sax("123456789012345678901234567890", recorder);
            check(recorder.events == std::vector<std::string> {"number:123456789012345678901234567890"},
                "J14 SAX: a number bigger than 64 bits keeps its text");
        }
        {
            // More than one 64 KiB chunk: the source refills and the counter sees every value
            std::string big = "[";
            for (int i = 0; i < 20000; ++i) {
                if (i != 0) big.push_back(',');
                big += std::to_string(i);
            }
            big.push_back(']');
            std::istringstream stream(big);
            sax_recorder recorder;
            json::parse_sax(stream, recorder);
            check(recorder.numbers == 20000 && recorder.events.front() == "[" && recorder.events.back() == "]"
                && recorder.events.size() == 20002, "J14 SAX: a stream of several chunks");
        }
        {
            sax_recorder recorder;
            json::parse_options options;
            options.allow_comments = true;
            options.allow_trailing_commas = true;
            json::parse_sax("/* c */ [1, // line\n 2,]", recorder, options);
            check(recorder.events == std::vector<std::string> {"[", "number:1", "number:2", "]"},
                "J14 SAX: comments and a trailing comma");
        }
        {
            sax_recorder recorder;
            json::parse_options options = json::parse_options::untrusted();
            throws<json::error_parsing>([&] { json::parse_sax(std::string(70, '['), recorder, options); }, "J14 SAX: max_depth");
            throws<json::error_parsing>([&] { json::parse_sax(R"({"a":1,"a":2})", recorder, options); }, "J14 SAX: duplicate key");
            throws<json::error_parsing>([&] { json::parse_sax("\"" + std::string(1024 * 1024 + 1, 'a') + "\"", recorder, options); },
                "J14 SAX: max_string_size");
            json::parse_options tiny;
            tiny.max_size = 2;
            throws<json::error_parsing>([&] { json::parse_sax("[1,2,3]", recorder, tiny); }, "J14 SAX: max_size");
            json::parse_options key_limit;
            key_limit.max_size = 2;
            key_limit.duplicate_key = json::duplicate_keys::error;
            throws<json::error_parsing>([&] { json::parse_sax(R"({"a":1,"b":2})", recorder, key_limit); },
                "J14 SAX: keys are charged to max_size");
            key_limit.max_size = 5;
            json::parse_sax(R"({"a":1,"b":2})", recorder, key_limit);
            check(recorder.events.back() == "}", "J14 SAX: keys and values fit max_size");
        }
        {
            sax_recorder recorder;
            throws<json::error_parsing>([&] { json::parse_sax("[1,]", recorder); }, "J14 SAX: a trailing comma without the option");
            try {
                json::parse_sax("{\n  \"a\" 1\n}", recorder);
                check(false, "J14 SAX: error position (no exception)");
            } catch (const json::error_parsing& e) {
                check(e.line() == 2 && e.column() == 7 && e.offset() == 8, "J14 SAX: error position line/column/offset");
            }
            throws<json::error_parsing>([&] { json::parse_sax("[1, 2] x", recorder); }, "J14 SAX: text after the end");
            throws<json::error_parsing>([&] { json::parse_sax("\"\\ud800\"", recorder); }, "J14 SAX: a lone surrogate");
        }
    }

    // Regression tests of the review findings
    void review_regression_tests() {
        // set_path: the intermediate objects must exist and be objects, for both value and object
        {
            json::object o;
            throws<json::error_no_key>([&] { o.set_path("a.b", 1); }, "object::set_path needs the intermediate objects");
            o["a"] = json::value::empty_object();
            o.set_path("a.b", 1);
            check(o.at_path("a.b").as_int() == 1, "object::set_path writes into an existing object");
            o["list"] = json::value::empty_array();
            o.set_path("list[0]", 2);
            check(o.at_path("list[0]").as_int() == 2, "object::set_path appends to an existing array");
            json::object missing_array;
            throws<json::error_no_key>([&] { missing_array.set_path("a[0]", 1); }, "object::set_path array needs the intermediate");
            json::object null_member;
            null_member["a"] = nullptr;
            throws<json::error_type>([&] { null_member.set_path("a.b", 1); }, "object::set_path through a null member");

            json::value null_root;
            throws<json::error_type>([&] { null_root.set_path("x", 1); }, "value::set_path of a null root");
            auto value_null_member = json::parse_value(R"({"a":null})");
            throws<json::error_type>([&] { value_null_member.set_path("a.b", 1); }, "value::set_path through a null member");
            throws<json::error_type>([&] { null_root.set_path("", 1); }, "value::set_path of an empty path");
            throws<json::error_type>([&] { o.set_path("", 1); }, "object::set_path of an empty path");
            throws<json::error_type>([&] { (void)null_root.emplace_path(""); }, "value::emplace_path of an empty path");
            json::object wrong_type;
            wrong_type["a"] = 1;
            try {
                wrong_type.set_path("a.b", 2);
                check(false, "object::set_path of a wrong type (no exception)");
            } catch (const json::error_type& e) {
                check(e.path() == "a", "object::set_path error names the full path");
            }
        }

        // moved-from values are empty (null), not a stale type with a null pointer
        {
            json::value source = json::parse_value("[1, 2]");
            json::value target = std::move(source);
            check(target.is_array() && target.size() == 2, "move keeps the array");
            check(source.is_null() && source.dump() == "null", "moved-from value is null");
            json::value object_source = json::parse_value(R"({"a":1})");
            target = std::move(object_source);
            check(target.is_object() && target.size() == 1, "move assignment keeps the object");
            check(object_source.is_null(), "move-assigned-from value is null");
        }

        // merge with a patch that is a value inside the document
        {
            auto aliased = json::parse_value(R"({"a":{"a":null,"b":2,"c":3,"d":4}})");
            aliased.merge(aliased["a"]);
            check(aliased.dump() == R"({"b":2,"c":3,"d":4})", "merge with a nested patch");
        }

        // a map with string_view/pointer keys cannot own its keys, so it is not offered by is<T>() / as<T>()
        check(!json::parse_value(R"({"a":1})").is<std::map<std::string_view, int>>(), "is<map<string_view>> is false");
        check(!json::parse_value(R"({"a":1})").is<std::map<const char*, int>>(), "is<map<const char*>> is false");

        // at_pointer reports the missing token and the pointer as key/path
        try {
            const auto pointer_doc = json::parse_value(R"({"a":{}})");
            (void) pointer_doc.at_pointer("/a/x");
            check(false, "at_pointer missing token (no exception)");
        } catch (const json::error_no_key& e) {
            check(e.key() == "x" && e.path() == "/a/x", "at_pointer missing token names the key and the pointer");
        }

        // paths: empty path is rejected equally, dots are parsed by the same rules as set_path
        {
            const auto nested = json::parse_value(R"({"a":{"b":2}})");
            check(nested.at_path("a..b").as_int() == 2, "value::at_path skips an empty segment between dots");
            check(nested.at_path("a.").is_object(), "value::at_path ignores a trailing dot");
            const auto nested_object = json::parse(nested.dump());
            check(nested_object.at_path("a..b").as_int() == 2, "object::at_path skips an empty segment");
            check(nested_object.at_path("a.").is_object(), "object::at_path ignores a trailing dot");
            check(nested.find_path("a..b") != nullptr && nested_object.find_path("a..b") != nullptr,
                "find_path skips an empty segment");

            const auto with_empty_key = json::parse_value(R"({"":{"a":1}})");
            throws<json::error_type>([&] { (void)with_empty_key.at_path("."); },
                "value::at_path of '.' is an empty path, not the empty key");
            throws<json::error_type>([&] { (void)with_empty_key.at_path(""); }, "value::at_path of \"\"");
            check(with_empty_key.find_path(".") == nullptr && with_empty_key.find_path("") == nullptr,
                "value::find_path of an empty path is nullptr");
            json::object empty_key_object;
            empty_key_object[""] = 1;
            throws<json::error_type>([&] { (void)empty_key_object.at_path(""); }, "object::at_path of \"\"");
            throws<json::error_type>([&] { (void)empty_key_object.at_path("."); }, "object::at_path of '.'");
            check(empty_key_object.find_path("") == nullptr && empty_key_object.find_path(".") == nullptr,
                "object::find_path of an empty path is nullptr");
        }

        // ensure_ascii escapes an invalid UTF-8 byte too, so the output stays 7-bit
        check(json::escape_string(std::string("\xFF", 1), true) == "\\u00ff", "ensure_ascii of an invalid UTF-8 byte");
        check(json::value(std::string("\xFF", 1)).dump({0, json::key_order::sorted, true}).find('\xFF') == std::string::npos,
            "ensure_ascii dump has no high bytes");

        // the error of at_path names the full path and the missing key for value and object alike
        {
            try {
                (void)json::parse_value(R"({"a":1})").at_path("x.y");
                check(false, "value::at_path missing first key (no exception)");
            } catch (const json::error_no_key& e) {
                check(e.key() == "x" && e.path() == "x.y", "value::at_path missing first key names the full path");
            }
            try {
                (void)json::parse(R"({"a":1})").at_path("x.y");
                check(false, "object::at_path missing first key (no exception)");
            } catch (const json::error_no_key& e) {
                check(e.key() == "x" && e.path() == "x.y", "object::at_path missing first key names the full path");
            }
        }

        // max_document_size limits the text, a stream, a file and the SAX parser
        {
            json::parse_options limited;
            limited.max_document_size = 5;
            check(json::parse_value("12345", limited).as_int() == 12345, "max_document_size allows the exact size");
            throws<json::error_parsing>([&] { (void)json::parse_value("123456", limited); }, "max_document_size of a string");
            std::istringstream stream("{\"a\":1}");
            throws<json::error_parsing>([&] { (void)json::parse(stream, limited); }, "max_document_size of a stream");
            std::istringstream value_stream("123456");
            throws<json::error_parsing>([&] { (void)json::parse_value(value_stream, limited); },
                "max_document_size of a value stream");
            sax_recorder recorder;
            throws<json::error_parsing>([&] { json::parse_sax("123456", recorder, limited); },
                "max_document_size of SAX from a string");
            std::istringstream sax_stream("123456");
            throws<json::error_parsing>([&] { json::parse_sax(sax_stream, recorder, limited); },
                "max_document_size of SAX from a stream");
            check(json::parse_options::untrusted().max_document_size == 16u * 1024u * 1024u,
                "untrusted() limits the document size");
        }

        // as<std::array> and is<T>
        {
            const auto array = json::parse_value("[1, 2, 3]").as<std::array<int, 3>>();
            check(array[0] == 1 && array[2] == 3, "as<std::array>");
            throws<json::error_type>([] { (void)json::parse_value("[1, 2]").as<std::array<int, 3>>(); }, "as<std::array> wrong size");
            check(json::parse_value("[1, 2]").is<std::array<int, 2>>() && !json::parse_value("[1, 2]").is<std::array<int, 3>>(),
                "is<std::array>");

            check(json::value("/tmp/x").is<std::filesystem::path>(), "is<path>");
            check(json::parse_value("[1, \"x\"]").is<std::pair<int, std::string>>(), "is<pair>");
            check(!json::parse_value("[1, \"x\"]").is<std::pair<int, int>>(), "is<pair> of a wrong element");
            check(json::parse_value("[1, 2]").is<std::tuple<int, int>>(), "is<tuple>");
            check(!json::parse_value("[1, 2]").is<std::tuple<int, int, int>>(), "is<tuple> of a wrong size");
            check(!json::parse_value("[\"a\"]").is<std::vector<int>>() && json::parse_value("[1]").is<std::vector<int>>(),
                "is<vector> checks the elements");
            check(json::parse_value(R"({"a":1})").is<std::map<std::string, int>>(), "is<map>");
            check(!json::parse_value(R"({"a":"x"})").is<std::map<std::string, int>>(), "is<map> checks the values");
            check(json::parse_value(R"({"a":1})").is<json::object>(), "is<object>");
        }

        // the path in the error of object::at_path is the path that the caller gave
        {
            try {
                const auto parsed = json::parse(R"({"a":{"b":1}})");
                (void) parsed.at_path("a.c");
                check(false, "object::at_path missing member (no exception)");
            } catch (const json::error_no_key& e) {
                check(std::string(e.what()).find("a.c") != std::string::npos, "object::at_path error names the full path");
            }
        }
    }
}

int main(const int argc, char** argv) {
    if (argc > 1) return run_suite(argv[1]);
    unit_tests();
    container_tests();
    conversion_tests();
    default_tests();
    error_tests();
    stream_tests();
    options_tests();
    printing_tests();
    building_tests();
    structure_tests();
    revision_tests();
    review_regression_tests();
    std::cout << (failures == 0 ? "JSON: all the unit tests have passed" : "JSON: some unit tests have failed") << std::endl;
    return failures == 0 ? 0 : 1;
}