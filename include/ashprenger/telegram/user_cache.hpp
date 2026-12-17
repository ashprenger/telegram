// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// In-memory cache of Telegram users with a TTL; can be filled from incoming updates automatically.

#ifndef ASHPRENGER_TELEGRAM_USER_CACHE_HPP
#define ASHPRENGER_TELEGRAM_USER_CACHE_HPP

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "types.hpp"

namespace ashprenger::telegram {

    // Thread-safe map user_id -> user with a time-to-live. The bot can call remember(update) on every incoming
    // update in middleware/on_update, so handlers have the full user object without an extra getChat call.
    class user_cache {
    public:
        using clock = std::chrono::steady_clock;

        // ttl <= 0 disables storing: remember() erases the user instead
        explicit user_cache(std::chrono::milliseconds ttl = std::chrono::milliseconds(3600000))
            : ttl_(ttl) {}

        // Changes the TTL for entries stored after the call
        void set_ttl(const std::chrono::milliseconds ttl) {
            std::lock_guard lock(mutex_);
            ttl_ = ttl;
        }

        // Stores or refreshes one user
        void remember(const user& info) {
            std::lock_guard lock(mutex_);
            const auto now = clock::now();
            if (ttl_.count() <= 0) {
                users_.erase(info.id);
                return;
            }
            users_[info.id] = entry {info, now + ttl_};
        }

        // Stores the author of a message, callback query, inline query or web_app_data update.
        void remember(const update& upd) {
            if (const auto* msg = upd.as_message()) {
                if (msg->from) remember(*msg->from);
            }
            if (upd.callback_query) remember(upd.callback_query->from);
            if (upd.inline_query) remember(upd.inline_query->from);
        }

        // Returns the cached user, or nullopt if it is absent or expired (expired entries are erased)
        [[nodiscard]] std::optional<user> find(const std::int64_t id) const {
            std::lock_guard lock(mutex_);
            const auto it = users_.find(id);
            if (it == users_.end()) return std::nullopt;
            if (it->second.expires <= clock::now()) {
                users_.erase(it);
                return std::nullopt;
            }
            return it->second.info;
        }

        // true when an alive entry exists for the id
        [[nodiscard]] bool contains(const std::int64_t id) const { return find(id).has_value(); }

        // Drops one user
        void erase(const std::int64_t id) {
            std::lock_guard lock(mutex_);
            users_.erase(id);
        }

        // Drops all users
        void clear() {
            std::lock_guard lock(mutex_);
            users_.clear();
        }

        // Number of not yet expired entries
        [[nodiscard]] std::size_t size() const {
            std::lock_guard lock(mutex_);
            const auto now = clock::now();
            std::size_t alive = 0;
            for (const auto& [id, item] : users_)
                if (item.expires > now) ++alive;
            return alive;
        }

    private:
        struct entry {
            user info;
            clock::time_point expires;
        };

        mutable std::mutex mutex_;
        std::chrono::milliseconds ttl_;
        mutable std::map<std::int64_t, entry> users_;
    };

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_USER_CACHE_HPP
