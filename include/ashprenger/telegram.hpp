// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Umbrella header of the Telegram Bot API and Telegram Mini Apps library.
//
// One include gives the whole component: the data model and keyboards, the asynchronous Bot API client, the update
// dispatcher (long polling and webhook), the HTTP client/server used by webhooks and Mini App backends, initData
// validation and the optional ergonomic, coroutine and blocking adapters. The headers also work standalone when only
// one part of the library is needed.

#ifndef ASHPRENGER_TELEGRAM_HPP
#define ASHPRENGER_TELEGRAM_HPP

#include "telegram/error.hpp"            // telegram::error, errc, error_exception
#include "telegram/types.hpp"            // user, chat, message, update, parse_command
#include "telegram/keyboard.hpp"         // inline/reply keyboards, WebApp buttons, menu buttons
#include "telegram/files.hpp"            // file_source: uploads from memory or a local file
#include "telegram/args.hpp"             // named *_args structs for designated initializers
#include "telegram/builders.hpp"         // fluent builders and callback_data validation
#include "telegram/crypto.hpp"           // HMAC-SHA256, hex/base64url, Ed25519 (OpenSSL)
#include "telegram/mini_app.hpp"         // WebApp initData parsing and validation
#include "telegram/l10n.hpp"             // localization catalog
#include "telegram/http_client.hpp"      // asynchronous HTTP/1.1(S) client
#include "telegram/api.hpp"              // asynchronous Bot API client
#include "telegram/generated_methods.hpp"// generated compact wrappers for extra Bot API methods
#include "telegram/http_server.hpp"      // asynchronous HTTP server for webhooks and Mini App backends
#include "telegram/mini_app_http.hpp"    // Mini App HTTP guard and helpers
#include "telegram/bot.hpp"              // update dispatcher, long polling, webhook attachment
#include "telegram/screen_session.hpp"   // ephemeral live-menu sessions (disappearing buttons)
#include "telegram/dialog.hpp"           // one-shot next-message conversations
#include "telegram/user_cache.hpp"       // thread-safe TTL cache of users
#include "telegram/mock_bot_api.hpp"     // public in-process mock Bot API for tests
#include "telegram/awaitable.hpp"        // optional C++20 coroutine adapter
#include "telegram/sync.hpp"             // optional blocking adapter

#endif //ASHPRENGER_TELEGRAM_HPP
