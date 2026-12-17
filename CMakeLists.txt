# Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.21)
project(ashprenger VERSION 0.1.0 LANGUAGES CXX)

# Boost is found by its own BoostConfig.cmake (the module FindBoost is gone from the new CMake)
if (POLICY CMP0167)
    cmake_policy(SET CMP0167 NEW)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Every component is a target of its own, so a user links only what he needs. The components that need third-party
# libraries can be switched off: a JSON-only build then has no dependency but the standard library.
option(ASHPRENGER_BUILD_TIMED "Build ashprenger::timed (Boost.Asio headers)" ON)
option(ASHPRENGER_BUILD_STREAMS "Build ashprenger::streams (Boost.Asio and OpenSSL)" ON)
option(ASHPRENGER_BUILD_TELEGRAM "Build ashprenger::telegram (Boost.Asio, OpenSSL, streams and json)" ON)

# The include folder and the language level are the same for all the components
function(ashprenger_component name)
    target_include_directories(${name} INTERFACE
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(${name} INTERFACE cxx_std_20)
endfunction()

# The containers: nothing but the standard library
add_library(ashprenger_containers INTERFACE
        include/ashprenger/containers.hpp
        include/ashprenger/containers/ectovector.hpp
        include/ashprenger/containers/unordered_map.hpp
        include/ashprenger/containers/unordered_set.hpp
        include/ashprenger/containers/vector.hpp
        include/ashprenger/version.hpp)
set_target_properties(ashprenger_containers PROPERTIES EXPORT_NAME containers)
ashprenger_component(ashprenger_containers)
add_library(ashprenger::containers ALIAS ashprenger_containers)

# JSON: <ashprenger/json.hpp>, it includes the containers headers
add_library(ashprenger_json INTERFACE
        include/ashprenger/json.hpp
        include/ashprenger/json/errors.hpp
        include/ashprenger/json/json.hpp
        include/ashprenger/json/object.hpp
        include/ashprenger/json/sax.hpp
        include/ashprenger/json/value.hpp)
set_target_properties(ashprenger_json PROPERTIES EXPORT_NAME json)
ashprenger_component(ashprenger_json)
target_link_libraries(ashprenger_json INTERFACE ashprenger_containers)
add_library(ashprenger::json ALIAS ashprenger_json)

# ASHPRENGER_COMPONENTS - the targets to export, ASHPRENGER_CONFIG_COMPONENTS - the names a user asks for in
# find_package(ashprenger COMPONENTS ...). The package config uses the second one to look up only the dependencies of
# the components that were actually requested.
set(ASHPRENGER_COMPONENTS ashprenger_containers ashprenger_json)
set(ASHPRENGER_CONFIG_COMPONENTS "containers" "json")

if (ASHPRENGER_BUILD_TIMED)
    add_library(ashprenger_timed INTERFACE include/ashprenger/containers/timed.hpp)
    set_target_properties(ashprenger_timed PROPERTIES EXPORT_NAME timed)
    ashprenger_component(ashprenger_timed)
    add_library(ashprenger::timed ALIAS ashprenger_timed)
    list(APPEND ASHPRENGER_COMPONENTS ashprenger_timed)
    list(APPEND ASHPRENGER_CONFIG_COMPONENTS "timed")
endif ()

if (ASHPRENGER_BUILD_STREAMS)
    add_library(ashprenger_streams INTERFACE
            include/ashprenger/streams.hpp
            include/ashprenger/streams/proxy.hpp
            include/ashprenger/streams/tcp_stream.hpp
            include/ashprenger/streams/tls.hpp)
    set_target_properties(ashprenger_streams PROPERTIES EXPORT_NAME streams)
    ashprenger_component(ashprenger_streams)
    add_library(ashprenger::streams ALIAS ashprenger_streams)
    list(APPEND ASHPRENGER_COMPONENTS ashprenger_streams)
    list(APPEND ASHPRENGER_CONFIG_COMPONENTS "streams")
endif ()

if (ASHPRENGER_BUILD_TELEGRAM AND NOT ASHPRENGER_BUILD_STREAMS)
    message(STATUS "ashprenger::telegram is skipped: ASHPRENGER_BUILD_STREAMS is OFF")
endif ()

# Boost.Asio is used by its header-only part; the stream needs OpenSSL and the store of the root certificates too
if (ASHPRENGER_BUILD_TIMED OR ASHPRENGER_BUILD_STREAMS OR (ASHPRENGER_BUILD_TELEGRAM AND ASHPRENGER_BUILD_STREAMS))
    find_package(Boost REQUIRED)
endif ()

if (ASHPRENGER_BUILD_TIMED)
    target_link_libraries(ashprenger_timed INTERFACE Boost::headers)
endif ()

if (ASHPRENGER_BUILD_STREAMS)
    find_package(OpenSSL REQUIRED)
    target_link_libraries(ashprenger_streams INTERFACE Boost::headers OpenSSL::SSL OpenSSL::Crypto)
    if (APPLE)
        target_link_libraries(ashprenger_streams INTERFACE "-framework Security" "-framework CoreFoundation")
    elseif (WIN32)
        target_link_libraries(ashprenger_streams INTERFACE crypt32)
    endif ()
endif ()

if (ASHPRENGER_BUILD_TELEGRAM AND ASHPRENGER_BUILD_STREAMS)
    add_library(ashprenger_telegram INTERFACE
            include/ashprenger/telegram.hpp
            include/ashprenger/telegram/api.hpp
            include/ashprenger/telegram/args.hpp
            include/ashprenger/telegram/awaitable.hpp
            include/ashprenger/telegram/bot.hpp
            include/ashprenger/telegram/builders.hpp
            include/ashprenger/telegram/crypto.hpp
            include/ashprenger/telegram/dialog.hpp
            include/ashprenger/telegram/error.hpp
            include/ashprenger/telegram/files.hpp
            include/ashprenger/telegram/generated_methods.hpp
            include/ashprenger/telegram/http_client.hpp
            include/ashprenger/telegram/http_server.hpp
            include/ashprenger/telegram/keyboard.hpp
            include/ashprenger/telegram/l10n.hpp
            include/ashprenger/telegram/mini_app.hpp
            include/ashprenger/telegram/mini_app_http.hpp
            include/ashprenger/telegram/mock_bot_api.hpp
            include/ashprenger/telegram/screen_session.hpp
            include/ashprenger/telegram/sync.hpp
            include/ashprenger/telegram/types.hpp
            include/ashprenger/telegram/user_cache.hpp)
    set_target_properties(ashprenger_telegram PROPERTIES EXPORT_NAME telegram)
    ashprenger_component(ashprenger_telegram)
    find_package(Threads REQUIRED)
    target_link_libraries(ashprenger_telegram INTERFACE ashprenger_json ashprenger_streams Boost::headers OpenSSL::Crypto Threads::Threads)
    add_library(ashprenger::telegram ALIAS ashprenger_telegram)
    list(APPEND ASHPRENGER_COMPONENTS ashprenger_telegram)
    list(APPEND ASHPRENGER_CONFIG_COMPONENTS "telegram")
endif ()

# The old name of the target (before the components were split): ashprenger was the containers. Kept for compatibility.
add_library(ashprenger ALIAS ashprenger_containers)
add_library(ashprenger::ashprenger ALIAS ashprenger_containers)

install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        PATTERN ".DS_Store" EXCLUDE
        PATTERN "Thumbs.db" EXCLUDE
        PATTERN "*.swp" EXCLUDE)
install(TARGETS ${ASHPRENGER_COMPONENTS} EXPORT ashprengerTargets)

# The license and the documents go with the headers: a bug report needs the version and the rules of the library
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(DIRECTORY docs/ DESTINATION ${CMAKE_INSTALL_DOCDIR} FILES_MATCHING PATTERN "*.md")
if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/telegram/telegram_guide_ru.pdf")
    install(FILES telegram/telegram_guide_ru.pdf DESTINATION ${CMAKE_INSTALL_DOCDIR}/telegram)
endif ()

install(EXPORT ashprengerTargets
        NAMESPACE ashprenger::
        FILE ashprengerTargets.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ashprenger)

configure_package_config_file(cmake/ashprengerConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/ashprengerConfig.cmake"
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ashprenger)

# The headers are the library, so the package does not depend on the architecture of the machine it was installed on
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/ashprengerConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMinorVersion
        ARCH_INDEPENDENT)

install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/ashprengerConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/ashprengerConfigVersion.cmake"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ashprenger)

option(ASHPRENGER_BUILD_TESTS "Build the tests of the library" ${PROJECT_IS_TOP_LEVEL})
if (ASHPRENGER_BUILD_TESTS)
    enable_testing()
    add_executable(json_test tests/json_test.cpp)
    target_link_libraries(json_test PRIVATE ashprenger::json)
    add_test(NAME json_unit COMMAND json_test)
    # The fixed subset of JSONTestSuite that lives in the repository (B4): no network, no git
    add_test(NAME json_corpus COMMAND json_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/json_corpus)

    add_executable(containers_test tests/containers_test.cpp)
    target_link_libraries(containers_test PRIVATE ashprenger::containers)
    add_test(NAME containers_unit COMMAND containers_test)

    # The timed containers put objects on a thread_pool in one test, so the test needs the threads as well
    if (TARGET ashprenger::timed)
        find_package(Threads REQUIRED)
        add_executable(timed_test tests/timed_test.cpp)
        target_link_libraries(timed_test PRIVATE ashprenger::timed Threads::Threads)
        add_test(NAME timed_unit COMMAND timed_test)
    endif ()

    # The Telegram tests run on the loopback with a mock Bot API server: no network and no real bot token
    if (TARGET ashprenger::telegram)
        find_package(Threads REQUIRED)
        add_executable(telegram_test tests/telegram_test.cpp)
        target_link_libraries(telegram_test PRIVATE ashprenger::telegram Threads::Threads)
        add_test(NAME telegram_unit COMMAND telegram_test)

        add_executable(telegram_extras_test tests/telegram_extras_test.cpp)
        target_link_libraries(telegram_extras_test PRIVATE ashprenger::telegram Threads::Threads)
        add_test(NAME telegram_extras_unit COMMAND telegram_extras_test)

        add_executable(screen_session_test tests/screen_session_test.cpp)
        target_link_libraries(screen_session_test PRIVATE ashprenger::telegram Threads::Threads)
        add_test(NAME screen_session_unit COMMAND screen_session_test)
    endif ()

    # The stream is tested on the loopback only: no network, no external server. One of the tests puts the stream on a
    # thread_pool, so the test needs the threads of the standard library as well
    if (TARGET ashprenger::streams)
        find_package(Threads REQUIRED)
        add_executable(tcp_stream_test tests/tcp_stream_test.cpp)
        target_link_libraries(tcp_stream_test PRIVATE ashprenger::streams Threads::Threads)
        add_test(NAME streams_local COMMAND tcp_stream_test)
    endif ()
endif ()

# libFuzzer of the parser (B4): clang only; the target is not built by default
option(ASHPRENGER_BUILD_FUZZERS "Build the libFuzzer targets (Clang only)" OFF)
if (ASHPRENGER_BUILD_FUZZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # Apple clang and some distributions ship clang without the fuzzer runtime: the target is made only when
    # -fsanitize=fuzzer can link, so the option does not break the configure of such a compiler
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-fsanitize=fuzzer")
    check_cxx_source_compiles(
        "extern \"C\" int LLVMFuzzerTestOneInput(const unsigned char*, unsigned long) { return 0; }"
        ASHPRENGER_HAS_LIBFUZZER)
    unset(CMAKE_REQUIRED_FLAGS)
    if (ASHPRENGER_HAS_LIBFUZZER)
        add_executable(json_fuzz tests/json_fuzz.cpp)
        target_link_libraries(json_fuzz PRIVATE ashprenger::json)
        target_compile_options(json_fuzz PRIVATE -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
        target_link_options(json_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    else ()
        message(STATUS "json_fuzz is skipped: ${CMAKE_CXX_COMPILER} has no libFuzzer runtime")
    endif ()
endif ()

# The examples: each one links a single component - the same targets a user of the library links (to-do 3.16)
option(ASHPRENGER_BUILD_EXAMPLES "Build the examples" ${PROJECT_IS_TOP_LEVEL})
if (ASHPRENGER_BUILD_EXAMPLES)
    add_executable(example_containers examples/containers.cpp)
    target_link_libraries(example_containers PRIVATE ashprenger::containers)

    add_executable(example_json examples/json.cpp)
    target_link_libraries(example_json PRIVATE ashprenger::json)

    if (TARGET ashprenger::timed)
        add_executable(example_timed examples/timed.cpp)
        target_link_libraries(example_timed PRIVATE ashprenger::timed)
    endif ()

    if (TARGET ashprenger::streams)
        add_executable(example_streams examples/streams.cpp)
        target_link_libraries(example_streams PRIVATE ashprenger::streams)
    endif ()

    if (TARGET ashprenger::telegram)
        add_executable(example_telegram_echo_bot examples/telegram_echo_bot.cpp)
        target_link_libraries(example_telegram_echo_bot PRIVATE ashprenger::telegram)
        add_test(NAME example_telegram_echo_bot_demo COMMAND example_telegram_echo_bot --demo)

        add_executable(example_telegram_webhook_bot examples/telegram_webhook_bot.cpp)
        target_link_libraries(example_telegram_webhook_bot PRIVATE ashprenger::telegram)
        add_test(NAME example_telegram_webhook_bot_demo COMMAND example_telegram_webhook_bot --demo)

        add_executable(example_telegram_mini_app examples/telegram_mini_app.cpp)
        target_link_libraries(example_telegram_mini_app PRIVATE ashprenger::telegram)
        target_compile_definitions(example_telegram_mini_app PRIVATE
                ASHPRENGER_TELEGRAM_MINI_APP_DIR="${CMAKE_CURRENT_SOURCE_DIR}/telegram/mini_app")
        add_test(NAME example_telegram_mini_app_demo COMMAND example_telegram_mini_app --demo)

        add_executable(example_telegram_simplified_bot examples/telegram_simplified_bot.cpp)
        target_link_libraries(example_telegram_simplified_bot PRIVATE ashprenger::telegram)
        add_test(NAME example_telegram_simplified_bot_demo COMMAND example_telegram_simplified_bot --demo)
    endif ()
endif ()
