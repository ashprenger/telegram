// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Umbrella header: includes all container headers (and timed.hpp when Boost.Asio is available).
//
// All container headers of the library: vector, unordered_map, unordered_set, ectovector and (when the Boost.Asio
// headers are available) the timed containers.

#ifndef ASHPRENGER_CONTAINERS_HPP
#define ASHPRENGER_CONTAINERS_HPP

#include "containers/ectovector.hpp"
#include "containers/unordered_map.hpp"
#include "containers/unordered_set.hpp"
#include "containers/vector.hpp"

#if __has_include(<boost/asio.hpp>)
#include "containers/timed.hpp"
#endif

#endif //ASHPRENGER_CONTAINERS_HPP