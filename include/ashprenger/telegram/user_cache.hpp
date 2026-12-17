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

        // ttl <= 0 disables storing: remember() erases the user instead. max_entries (0 = unlimited) caps the number
        // of cached users; expired entries are purged and, when the cache is full, the entry closest to expiry is
        // evicted so the map cannot grow without bound.
        explicit user_cache(std::chrono::milliseconds ttl = std::chrono::milliseconds(3600000),
            const std::size_t max_entries = 100000)
            : ttl_(ttl), max_entries_(max_entries) {}

        // Changes the TTL for entries stored after the call
        void set_ttl(const std::chrono::milliseconds ttl) {
            std::lock_guard lock(mutex_);
            ttl_ = ttl;
        }

        // Removes all expired entries
        void purge_expired() {
            std::lock_guard lock(mutex_);
            purge_expired_locked(clock::now());
        }

        // Stores or refreshes one user
        void remember(const user& info) {
            std::lock_guard lock(mutex_);
            const auto now = clock::now();
            if (ttl_.count() <= 0) {
                erase_locked(info.id);
                return;
            }
            purge_expired_locked(now);
            if (max_entries_ != 0 && users_.size() >= max_entries_ && !users_.contains(info.id)) {
                while (!expiry_.empty() && users_.size() >= max_entries_) {
                    const auto oldest = expiry_.begin();
                    users_.erase(oldest->second);
                    expiry_.erase(oldest);
                }
            }
            erase_locked(info.id);
            const auto expires = now + ttl_;
            users_.emplace(info.id, entry {info, expires});
            expiry_.emplace(expires, info.id);
        }

        // Stores the author of a message, callback query, inline query or web_app_data update.
        void remember(const update& upd) {
            if (const auto* msg = upd.as_message()) {
                if (msg->from) remember(*msg->from);
            }
            if (upd.callback_query) remember(upd.callback_query->from);
            if (upd.inline_query) remember(upd.inline_query->from);
            if (upd.chosen_inline_result) remember(upd.chosen_inline_result->from);
            if (upd.pre_checkout_query) remember(upd.pre_checkout_query->from);
        }

        // Returns the cached user, or nullopt if it is absent or expired (expired entries are erased)
        [[nodiscard]] std::optional<user> find(const std::int64_t id) const {
            std::lock_guard lock(mutex_);
            const auto it = users_.find(id);
            if (it == users_.end()) return std::nullopt;
            if (it->second.expires <= clock::now()) {
                const auto expires = it->second.expires;
                users_.erase(it);
                erase_expiry_locked(expires, id);
                return std::nullopt;
            }
            return it->second.info;
        }

        // true when an alive entry exists for the id
        [[nodiscard]] bool contains(const std::int64_t id) const { return find(id).has_value(); }

        // Drops one user
        void erase(const std::int64_t id) {
            std::lock_guard lock(mutex_);
            erase_locked(id);
        }

        // Drops all users
        void clear() {
            std::lock_guard lock(mutex_);
            users_.clear();
            expiry_.clear();
        }

        // Number of not yet expired entries (expired ones are purged)
        [[nodiscard]] std::size_t size() const {
            std::lock_guard lock(mutex_);
            purge_expired_locked(clock::now());
            return users_.size();
        }

    private:
        struct entry {
            user info;
            clock::time_point expires;
        };

        void erase_expiry_locked(const clock::time_point expires, const std::int64_t id) const {
            const auto range = expiry_.equal_range(expires);
            for (auto it = range.first; it != range.second; ++it) {
                if (it->second == id) {
                    expiry_.erase(it);
                    return;
                }
            }
        }

        void erase_locked(const std::int64_t id) {
            const auto it = users_.find(id);
            if (it == users_.end()) return;
            const auto expires = it->second.expires;
            users_.erase(it);
            erase_expiry_locked(expires, id);
        }

        void purge_expired_locked(const clock::time_point now) const {
            while (!expiry_.empty() && expiry_.begin()->first <= now) {
                const auto oldest = expiry_.begin();
                users_.erase(oldest->second);
                expiry_.erase(oldest);
            }
        }

        mutable std::mutex mutex_;
        std::chrono::milliseconds ttl_;
        std::size_t max_entries_ {100000};
        mutable std::map<std::int64_t, entry> users_;
        mutable std::multimap<clock::time_point, std::int64_t> expiry_;
    };

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_USER_CACHE_HPP
