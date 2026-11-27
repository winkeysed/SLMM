#pragma once

// Кэш скачанных треков: имя файла по источнику и id, расширение по типу
// содержимого, вытеснение самых старых файлов по лимиту размера. Здесь только
// чистые расчёты: папки читает вызывающий код, поэтому политику можно
// проверить без диска и без сети.

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "core/music_source.h"

namespace slmm {

// Подпапка кэша на источник: <кэш>/audio/<источник>/<файл>.
inline std::string_view cacheSourceFolder(SourceKind kind) {
    switch (kind) {
        case SourceKind::Local: return "local";
        case SourceKind::SoundCloud: return "soundcloud";
        case SourceKind::Deezer: return "deezer";
        case SourceKind::Spotify: return "spotify";
        case SourceKind::Unknown: return "unknown";
    }
    return "unknown";
}

// Хэш FNV-1a: нужен, чтобы разные id с одинаковым началом не попали в один
// файл после обрезки длинного имени.
inline std::uint32_t cacheHash(std::string_view text) {
    std::uint32_t hash = 2166136261u;
    for (const char c : text) {
        hash ^= static_cast<std::uint8_t>(c);
        hash *= 16777619u;
    }
    return hash;
}

// id в безопасный для имени файла вид: буквы, цифры, «-», «_» и «.»; всё
// остальное (включая «/» у ссылки) заменяется подчёркиванием.
inline std::string cacheSafeName(std::string_view id, std::size_t limit = 48) {
    std::string out;
    out.reserve(std::min(id.size(), limit));
    for (const char c : id) {
        if (out.size() >= limit) break;
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                           c == '_' || c == '.';
        out.push_back(plain ? c : '_');
    }
    while (!out.empty() && out.front() == '.') out.erase(out.begin());
    return out;
}

// Расширение из адреса потока: подпись CDN оканчивается на .mp3/.m4a/.ogg,
// но может и не оканчиваться ничем — тогда берётся mp3.
inline std::string cacheExtensionFromUrl(std::string_view url) {
    const std::size_t query = url.find_first_of("?#");
    if (query != std::string_view::npos) url = url.substr(0, query);
    const std::size_t dot = url.find_last_of('.');
    const std::size_t slash = url.find_last_of('/');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) return ".mp3";
    // cacheSafeName снимает ведущие точки, поэтому сама точка возвращается вручную.
    std::string extension = cacheSafeName(url.substr(dot + 1), 6);
    for (char& c : extension) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (extension.size() < 2) return ".mp3";
    return "." + extension;
}

// Расширение по Content-Type или MIME транскодинга.
inline std::string cacheExtensionFromContentType(std::string_view type) {
    if (type.rfind("audio/mpeg", 0) == 0 || type.rfind("audio/mp3", 0) == 0) return ".mp3";
    if (type.rfind("audio/mp4", 0) == 0 || type.rfind("audio/aac", 0) == 0 || type.rfind("audio/x-m4a", 0) == 0) {
        return ".m4a";
    }
    if (type.rfind("audio/ogg", 0) == 0 || type.rfind("audio/opus", 0) == 0) return ".ogg";
    if (type.rfind("audio/wav", 0) == 0 || type.rfind("audio/x-wav", 0) == 0) return ".wav";
    return {};
}

// Имя файла в кэше: <id>-<hash>.<ext>. Читаемое начало помогает глазами
// находить трек в папке, хэш снимает совпадения после обрезки.
inline std::string cacheFileName(std::string_view id, std::string_view extension) {
    std::string name = cacheSafeName(id);
    if (name.empty()) name = "track";
    const std::uint32_t hash = cacheHash(id);
    static const char* const digits = "0123456789abcdef";
    std::string tail = "-";
    for (int shift = 28; shift >= 0; shift -= 4) tail.push_back(digits[(hash >> shift) & 0xFu]);

    std::string suffix = cacheSafeName(extension, 8);
    if (suffix.size() < 2 || suffix.front() != '.') suffix = ".mp3";
    return name + tail + suffix;
}

// Один файл кэша на диске: размер и время изменения для вытеснения по LRU.
struct CacheEntry {
    std::filesystem::path path;
    std::uint64_t size = 0;
    std::int64_t modifiedMs = 0;  // 0 — время неизвестно, такой файл вытесняется первым
};

inline std::uint64_t cacheTotalBytes(const std::vector<CacheEntry>& entries) {
    std::uint64_t total = 0;
    for (const CacheEntry& entry : entries) total += entry.size;
    return total;
}

// Что удалить, чтобы кэш влез в лимит. limitBytes == 0 — без лимита, ничего не
// удаляем. keep — только что скачанный файл: его не трогаем никогда, иначе
// загрузка тут же стёрла бы свой результат. Самые старые файлы уходят первыми.
inline std::vector<std::filesystem::path> planCacheEviction(std::vector<CacheEntry> entries, std::uint64_t limitBytes,
                                                           const std::filesystem::path& keep = {}) {
    std::vector<std::filesystem::path> victims;
    if (limitBytes == 0) return victims;

    std::sort(entries.begin(), entries.end(), [](const CacheEntry& left, const CacheEntry& right) {
        if (left.modifiedMs != right.modifiedMs) return left.modifiedMs < right.modifiedMs;
        return left.path < right.path;  // одинаковое время — устойчивый порядок
    });

    std::uint64_t total = cacheTotalBytes(entries);
    for (const CacheEntry& entry : entries) {
        if (total <= limitBytes) break;
        if (!keep.empty() && entry.path == keep) continue;
        victims.push_back(entry.path);
        total -= std::min(total, entry.size);
    }
    return victims;
}

}  // namespace slmm
