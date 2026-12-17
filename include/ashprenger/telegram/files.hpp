// Copyright (c) 2026 Alexander Shprenger <alexander@shprenger.com>
// SPDX-License-Identifier: MIT
//
// File sources for uploads: bytes in memory or a local file with automatic filename and MIME type.

#ifndef ASHPRENGER_TELEGRAM_FILES_HPP
#define ASHPRENGER_TELEGRAM_FILES_HPP

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ashprenger::telegram {

    // Describes a file for sendPhoto/sendDocument/... uploads. from_path() remembers the path and reads the bytes in
    // the background worker of the API client (so the io_context is not blocked); from_data() keeps the bytes.
    struct file_source {
        std::string filename;
        std::string content_type;
        std::optional<std::filesystem::path> path;
        std::string data;

        // true when the bytes are read from a local file on demand (from_path)
        [[nodiscard]] bool from_file() const noexcept { return path.has_value(); }
        [[nodiscard]] bool empty() const noexcept { return !path && data.empty(); }

        // Content type by the file extension (jpg, png, pdf, mp4, ...); octet-stream for unknown ones
        static std::string guess_content_type(const std::string_view filename) {
            const auto dot = filename.rfind('.');
            std::string extension;
            if (dot != std::string_view::npos) {
                extension = std::string(filename.substr(dot));
                for (char& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (extension == ".jpg" || extension == ".jpeg") return "image/jpeg";
            if (extension == ".png") return "image/png";
            if (extension == ".webp") return "image/webp";
            if (extension == ".gif") return "image/gif";
            if (extension == ".bmp") return "image/bmp";
            if (extension == ".tif" || extension == ".tiff") return "image/tiff";
            if (extension == ".svg") return "image/svg+xml";
            if (extension == ".mp4" || extension == ".m4v") return "video/mp4";
            if (extension == ".mov") return "video/quicktime";
            if (extension == ".webm") return "video/webm";
            if (extension == ".mp3") return "audio/mpeg";
            if (extension == ".m4a") return "audio/mp4";
            if (extension == ".ogg" || extension == ".oga" || extension == ".opus") return "audio/ogg";
            if (extension == ".wav") return "audio/wav";
            if (extension == ".flac") return "audio/flac";
            if (extension == ".pdf") return "application/pdf";
            if (extension == ".zip") return "application/zip";
            if (extension == ".gz" || extension == ".tgz") return "application/gzip";
            if (extension == ".txt" || extension == ".log" || extension == ".csv") return "text/plain";
            if (extension == ".json") return "application/json";
            if (extension == ".html" || extension == ".htm") return "text/html";
            if (extension == ".xml") return "application/xml";
            if (extension == ".sticker" || extension == ".tgs") return "application/x-tgsticker";
            return "application/octet-stream";
        }

        // A local file: the filename and MIME type are taken from the path, the bytes are read at send time
        static file_source from_path(std::filesystem::path file_path, std::string mime = {}) {
            file_source source;
            source.filename = file_path.filename().string();
            if (source.filename.empty()) throw std::invalid_argument("file_source::from_path: empty filename");
            source.content_type = mime.empty() ? guess_content_type(source.filename) : std::move(mime);
            source.path = std::move(file_path);
            return source;
        }

        // Bytes already in memory with an explicit filename
        static file_source from_data(std::string name, std::string bytes, std::string mime = {}) {
            file_source source;
            source.filename = std::move(name);
            if (source.filename.empty()) source.filename = "file";
            source.content_type = mime.empty() ? guess_content_type(source.filename) : std::move(mime);
            source.data = std::move(bytes);
            return source;
        }

        // Reads the bytes; from_path() reads the file, from_data() returns the stored bytes
        [[nodiscard]] std::string read() const {
            if (!path) return data;
            std::ifstream input(*path, std::ios::binary);
            if (!input) throw std::runtime_error("Cannot open the file: " + path->string());
            return std::string((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        }
    };

} // namespace ashprenger::telegram

#endif //ASHPRENGER_TELEGRAM_FILES_HPP
