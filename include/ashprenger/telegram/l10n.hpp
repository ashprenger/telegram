// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// Small localization helper: string catalog with language fallback and {name} placeholders.

#ifndef ASHPRENGER_TELEGRAM_L10N_HPP
#define ASHPRENGER_TELEGRAM_L10N_HPP

#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace ashprenger::telegram::l10n {

    // A catalog of translations. Language codes are matched case-insensitively; "ru-RU" falls back to "ru", then to the
    // fallback language ("en" by default), then to the key itself. The catalog is thread-safe for concurrent reads
    // after configuration; add translations before serving traffic.
    class catalog {
    public:
        explicit catalog(std::string fallback = "en") : fallback_(normalize(fallback)) {}

        // Adds one translation; returns *this for chaining
        catalog& add(std::string language, std::string key, std::string text) {
            languages_[normalize(language)][std::move(key)] = std::move(text);
            return *this;
        }

        // Adds several key/text pairs for one language: add_many("ru", {{"hi", "Привет"}, ...})
        catalog& add_many(const std::string_view language,
            const std::initializer_list<std::pair<std::string_view, std::string_view>> entries) {
            auto& bucket = languages_[normalize(language)];
            for (const auto& [key, text] : entries) bucket[std::string(key)] = std::string(text);
            return *this;
        }

        // true when the key can be resolved for the language (own language or the fallback)
        [[nodiscard]] bool has(const std::string_view language, const std::string_view key) const {
            return find(language, key) != nullptr;
        }

        // Translates the key; returns the key itself when no translation exists
        [[nodiscard]] std::string tr(const std::string_view language, const std::string_view key) const {
            if (const std::string* text = find(language, key)) return *text;
            return std::string(key);
        }

        // Replaces {name} placeholders in one pass; substituted values are never re-scanned for placeholders
        [[nodiscard]] std::string tr(const std::string_view language, const std::string_view key,
            const std::initializer_list<std::pair<std::string_view, std::string_view>> args) const {
            const std::string text = tr(language, key);
            std::string result;
            result.reserve(text.size());
            std::size_t pos = 0;
            while (pos < text.size()) {
                const auto open = text.find('{', pos);
                if (open == std::string::npos) {
                    result.append(text, pos, std::string::npos);
                    break;
                }
                result.append(text, pos, open - pos);
                const auto close = text.find('}', open + 1);
                if (close == std::string::npos) {
                    result.append(text, open, std::string::npos);
                    break;
                }
                const std::string_view name(text.data() + open + 1, close - open - 1);
                bool replaced = false;
                for (const auto& [arg_name, arg_value] : args) {
                    if (arg_name == name) {
                        result.append(arg_value);
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) result.append(text, open, close - open + 1);
                pos = close + 1;
            }
            return result;
        }

        // Number of configured languages (including the fallback)
        [[nodiscard]] std::size_t language_count() const noexcept { return languages_.size(); }

    private:
        // "ru-RU"/"ru_RU" -> "ru", lowercased
        static std::string normalize(const std::string_view language) {
            std::string result;
            for (const char c : language) {
                if (c == '-' || c == '_') break;
                result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
            return result;
        }

        [[nodiscard]] const std::string* find(const std::string_view language, const std::string_view key) const {
            const std::string lang = normalize(language);
            if (const auto it = languages_.find(lang); it != languages_.end()) {
                if (const auto found = it->second.find(std::string(key)); found != it->second.end())
                    return &found->second;
            }
            if (const auto it = languages_.find(fallback_); it != languages_.end()) {
                if (const auto found = it->second.find(std::string(key)); found != it->second.end())
                    return &found->second;
            }
            return nullptr;
        }

        std::string fallback_;
        std::map<std::string, std::map<std::string, std::string>> languages_;
    };

} // namespace ashprenger::telegram::l10n

#endif //ASHPRENGER_TELEGRAM_L10N_HPP
