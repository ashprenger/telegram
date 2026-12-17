// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// libFuzzer of the JSON parser (B4). The parser is the only place that takes untrusted input, so the fuzz target
// checks every byte sequence with the limits of an untrusted side: no crash, no leak, no unbounded memory.
// Build: cmake -DASHPRENGER_BUILD_FUZZERS=ON -DCMAKE_CXX_COMPILER=clang++ && cmake --build build --target json_fuzz

#include <ashprenger/json.hpp>

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace {
    struct quiet_sax_handler : ashprenger::json::sax_handler {};
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, const std::size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    const auto options = ashprenger::json::parse_options::untrusted();
    try {
        (void)ashprenger::json::parse_value(text, options);
    } catch (const ashprenger::json::error&) {
    }
    try {
        quiet_sax_handler handler;
        ashprenger::json::parse_sax(text, handler, options);
    } catch (const ashprenger::json::error&) {
    }
    return 0;
}