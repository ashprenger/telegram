// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// JSON: read a document, walk it, change it, write it back.
// Links a single target: ashprenger::json (no Boost, no OpenSSL is needed for it).

#include <ashprenger/json.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>

namespace {
    // A configuration as it comes from a file: the whole text is one JSON object
    constexpr std::string_view config_text = R"(
{
    "server": "imap.example.org",
    "port": 993,
    "tls": true,
    "auth": ["PLAIN", "SCRAM-SHA-256"],
    "limits": {"command": 30, "connect": 10}
}
)";
}

int main() {
    using namespace ashprenger;

    json::object config = json::parse(config_text);

    // get<T>(): the member as T, or the default value when there is no such member (or it is null)
    std::cout << config.get<std::string>("server", "localhost") << ":"
              << config.get<std::int64_t>("port", 143) << '\n';

    // A nested member: find_path() gives nullptr instead of an exception, at_path() throws
    if (const json::value* command_timeout = config.find_path("limits.command"))
        std::cout << "command timeout: " << command_timeout->as_int() << " s\n";

    // A member that is not there yet: operator[] adds it, a value of any type is accepted
    config["user"] = "alice";
    config["auth"].push_back("XOAUTH2");    // the member holds an array, so it takes one more element

    // An optional member: find_value() gives nullptr when it is missing, get<T>() gives the default value
    if (const json::value* user = config.find_value("user"))
        std::cout << "user: " << user->as_string() << ", password: " << config.get<std::string>("password", "none") << '\n';

    // Writing it back: the members are sorted by name, so the same document gives the same text every time
    std::cout << config.as_string(2) << '\n';

    // A path that is missing: at_path() throws json::error_no_key (at() is the map interface, it throws
    // std::out_of_range - the difference is known, see to-do 8.4)
    try {
        (void) config.at_path("limits.idle");
    } catch (const json::error_no_key& error) {
        std::cout << "error: " << error.what() << '\n';
    }

    return 0;
}