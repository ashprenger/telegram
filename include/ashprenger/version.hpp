// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Library version constants (keep in sync with CMake project VERSION).
//
// The version of the library (the same as project(... VERSION) in CMakeLists.txt and the package config)

#ifndef ASHPRENGER_VERSION_HPP
#define ASHPRENGER_VERSION_HPP

#define ASHPRENGER_VERSION_MAJOR 0
#define ASHPRENGER_VERSION_MINOR 1
#define ASHPRENGER_VERSION_PATCH 0
#define ASHPRENGER_VERSION "0.1.0"

namespace ashprenger {
    inline constexpr const char* version = ASHPRENGER_VERSION;
}

#endif //ASHPRENGER_VERSION_HPP