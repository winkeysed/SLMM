#pragma once

// Чистый разбор ответов LRCLIB и выбор лучшего совпадения. Никакой сети: по JSON
// получаем записи, по метаданным трека выбираем подходящую, а готовый текст
// переводим в LRC — тот же формат, что читает core/lyrics.h.
//
// LRCLIB отдаёт два поля: `syncedLyrics` (готовый LRC с метками) и `plainLyrics`
// (текст без времени). Если синхронного текста нет, строки раскладываются по
// длительности равномерно — это приблизительно, но лучше, чем пустой экран.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"
#include "net/url.h"

namespace slmm {
namespace source {

// Что известно о треке к моменту запроса. Длительность в миллисекундах: 0 —
// неизвестна, тогда подбор идёт только по именам.
struct LrcLibQuery {
    std::string artist;
    std::string track;
    std::string album;
    int durationMs = 0;
};

// Запись LRCLIB. `duration` приходит в секундах, иногда дробным числом.
struct LrcLibRecord {
    long long id = 0;
    std::string trackName;
    std::string artistName;
    std::string albumName;
    int durationSeconds = 0;
    bool instrumental = false;
    std::string plainLyrics;
    std::string syncedLyrics;

    bool hasSynced() const { return !syncedLyrics.empty(); }
    bool hasLyrics() const { return hasSynced() || !plainLyrics.empty(); }
};

inline constexpr std::string_view kLrcLibBaseUrl = "https://lrclib.net";

namespace detail {

inline std::string lrcString(const JsonValue& object, std::string_view key) {
    const JsonValue* value = object.find(key);
    if (!value) return {};
    if (value->type == JsonType::String) return value->text;
    return {};
}

inline long long lrcInt(const JsonValue& object, std::string_view key, long long fallback = 0) {
    const JsonValue* value = object.find(key);
    if (!value || value->type != JsonType::Number) return fallback;
    return static_cast<long long>(std::llround(std::clamp(value->number, -9.0e15, 9.0e15)));
}

inline bool lrcBool(const JsonValue& object, std::string_view key) {
    const JsonValue* value = object.find(key);
    return value && value->type == JsonType::Bool && value->boolean;
}

// Свёртка для сравнения имён: нижний регистр, без пунктуации, одиночные пробелы.
// Байты вне ASCII не трогаем — UTF-8-буквы сравниваются как есть, этого хватает.
inline std::string lrcFold(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool pendingSpace = false;
    for (const char raw : text) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (c < 0x80) {
            if (std::isalnum(c)) {
                if (pendingSpace && !out.empty()) out.push_back(' ');
                pendingSpace = false;
                out.push_back(static_cast<char>(std::tolower(c)));
            } else {
                pendingSpace = true;
            }
        } else {
            if (pendingSpace && !out.empty()) out.push_back(' ');
            pendingSpace = false;
            out.push_back(raw);
        }
    }
    return out;
}

// 100 — имена совпали, 60 — одно входит в другое, 0 — не похожи.
inline int lrcNameScore(std::string_view left, std::string_view right) {
    const std::string a = lrcFold(left);
    const std::string b = lrcFold(right);
    if (a.empty() || b.empty()) return 0;
    if (a == b) return 100;
    if (a.find(b) != std::string::npos || b.find(a) != std::string::npos) return 60;
    return 0;
}

inline bool lrcRecordObject(const JsonValue& object, LrcLibRecord& out) {
    if (object.type != JsonType::Object) return false;
    out.id = lrcInt(object, "id");
    out.trackName = lrcString(object, "trackName");
    out.artistName = lrcString(object, "artistName");
    out.albumName = lrcString(object, "albumName");
    out.durationSeconds = static_cast<int>(std::max(0LL, lrcInt(object, "duration")));
    out.instrumental = lrcBool(object, "instrumental");
    out.plainLyrics = lrcString(object, "plainLyrics");
    out.syncedLyrics = lrcString(object, "syncedLyrics");
    return true;
}

}  // namespace detail

// Точный запрос: /api/get?artist_name=&track_name=&album_name=&duration=
inline std::string lrcLibGetUrl(const LrcLibQuery& query, std::string_view base = kLrcLibBaseUrl) {
    std::string url(base);
    url += "/api/get?artist_name=";
    url += net::encodeFormValue(query.artist);
    url += "&track_name=";
    url += net::encodeFormValue(query.track);
    if (!query.album.empty()) {
        url += "&album_name=";
        url += net::encodeFormValue(query.album);
    }
    if (query.durationMs > 0) {
        url += "&duration=";
        url += std::to_string(query.durationMs / 1000);
    }
    return url;
}

// Запасной путь: /api/search?q= — сервер сам ищет по строке.
inline std::string lrcLibSearchUrl(const LrcLibQuery& query, std::string_view base = kLrcLibBaseUrl) {
    std::string text = query.track;
    if (!query.artist.empty()) {
        if (!text.empty()) text += ' ';
        text += query.artist;
    }
    std::string url(base);
    url += "/api/search?q=";
    url += net::encodeFormValue(text);
    return url;
}

// Ответ /api/get — один объект. 404 сюда не попадает: сетевой слой отдаёт статус.
inline bool parseLrcLibGetResponse(std::string_view text, LrcLibRecord& out, std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (root.type != JsonType::Object) {
        error = "ответ LRCLIB — не объект";
        return false;
    }
    if (!detail::lrcRecordObject(root, out)) {
        error = "ответ LRCLIB не разобран";
        return false;
    }
    return true;
}

// Ответ /api/search — массив записей. Битые элементы пропускаются.
inline bool parseLrcLibSearchResponse(std::string_view text, std::vector<LrcLibRecord>& out, std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (root.type != JsonType::Array) {
        error = "ответ поиска LRCLIB — не массив";
        return false;
    }
    for (const JsonValue& item : root.items) {
        LrcLibRecord record;
        if (detail::lrcRecordObject(item, record) && record.hasLyrics()) out.push_back(std::move(record));
    }
    return true;
}

// Разница длительностей в секундах; -1 — сравнить нельзя.
inline int lrcLibDurationDelta(const LrcLibRecord& record, const LrcLibQuery& query) {
    if (query.durationMs <= 0 || record.durationSeconds <= 0) return -1;
    const int querySeconds = (query.durationMs + 500) / 1000;
    return std::abs(record.durationSeconds - querySeconds);
}

// Оценка совпадения: название трека важнее исполнителя, длительность уточняет.
// Максимум 140; порог выбора — kLrcLibMatchThreshold.
inline int lrcLibMatchScore(const LrcLibRecord& record, const LrcLibQuery& query) {
    const int trackScore = detail::lrcNameScore(record.trackName, query.track);
    const int artistScore = detail::lrcNameScore(record.artistName, query.artist);
    int durationBonus = 0;
    const int delta = lrcLibDurationDelta(record, query);
    if (delta >= 0) {
        if (delta <= 1) durationBonus = 40;
        else if (delta <= 3) durationBonus = 30;
        else if (delta <= 5) durationBonus = 20;
        else if (delta <= 10) durationBonus = 10;
        else if (delta > 20) durationBonus = -20;
    }
    return (trackScore * 3) / 5 + (artistScore * 2) / 5 + durationBonus;
}

inline constexpr int kLrcLibMatchThreshold = 70;

// Индекс лучшего совпадения или -1. Ничья решается в пользу первого: порядок
// ответа LRCLIB уже отсортирован по релевантности.
inline int bestLrcLibMatch(const std::vector<LrcLibRecord>& records, const LrcLibQuery& query) {
    int best = -1;
    int bestScore = kLrcLibMatchThreshold;
    for (std::size_t index = 0; index < records.size(); ++index) {
        const int score = lrcLibMatchScore(records[index], query);
        if (score > bestScore) {
            bestScore = score;
            best = static_cast<int>(index);
        }
    }
    return best;
}

namespace detail {

// Общие теги LRC: core/lyrics.h их пропускает, а плееры и редакторы понимают.
inline std::string lrcHeader(const LrcLibRecord& record) {
    std::string header;
    if (!record.trackName.empty()) header += "[ti:" + record.trackName + "]\n";
    if (!record.artistName.empty()) header += "[ar:" + record.artistName + "]\n";
    if (!record.albumName.empty()) header += "[al:" + record.albumName + "]\n";
    header += "[by:LRCLIB]\n";
    return header;
}

inline std::string lrcTimestamp(int milliseconds) {
    const int clamped = std::max(0, milliseconds);
    char buffer[24]{};
    std::snprintf(buffer, sizeof buffer, "[%02d:%02d.%03d]", clamped / 60000, (clamped / 1000) % 60,
                  clamped % 1000);
    return buffer;
}

inline std::string lrcNormalizeNewlines(std::string text) {
    std::string out;
    out.reserve(text.size() + 1);
    for (std::size_t index = 0; index < text.size(); ++index) {
        if (text[index] == '\r') {
            if (index + 1 < text.size() && text[index + 1] == '\n') continue;
            out.push_back('\n');
        } else {
            out.push_back(text[index]);
        }
    }
    if (!out.empty() && out.back() != '\n') out.push_back('\n');
    return out;
}

}  // namespace detail

// Готовый LRC. Синхронный текст берём как есть; обычный раскладываем по
// длительности с шагом не меньше секунды. Пустой текст — пустая строка.
inline std::string lrcLibLyrics(const LrcLibRecord& record, int durationMs) {
    if (record.hasSynced()) {
        return detail::lrcNormalizeNewlines(detail::lrcHeader(record) + record.syncedLyrics);
    }
    if (record.plainLyrics.empty()) return {};

    std::vector<std::string> lines;
    std::string current;
    for (const char c : record.plainLyrics) {
        if (c == '\r') continue;
        if (c == '\n') {
            if (!current.empty()) lines.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) lines.push_back(current);
    if (lines.empty()) return {};

    int duration = durationMs > 0 ? durationMs : record.durationSeconds * 1000;
    if (duration <= 0) duration = static_cast<int>(lines.size()) * 4000;  // грубая оценка
    const int step = std::max(1000, (duration * 95 / 100) / static_cast<int>(lines.size()));

    std::string result = detail::lrcHeader(record);
    for (std::size_t index = 0; index < lines.size(); ++index) {
        result += detail::lrcTimestamp(static_cast<int>(index) * step);
        result += lines[index];
        result.push_back('\n');
    }
    return result;
}

// Ключ кэша и защиты от повторных запросов: имена без регистра, плюс секунды.
inline std::string lrcLibCacheKey(const LrcLibQuery& query) {
    std::string key = detail::lrcFold(query.artist);
    key += '\x1f';
    key += detail::lrcFold(query.track);
    key += '\x1f';
    key += std::to_string(query.durationMs > 0 ? query.durationMs / 1000 : 0);
    return key;
}

// Имя файла кэша: читаемое начало и короткий хеш от полного ключа, чтобы
// одноимённые треки разных исполнителей не затирали друг друга.
inline std::string lrcLibCacheFileName(const LrcLibQuery& query) {
    std::string base = query.artist;
    if (!base.empty() && !query.track.empty()) base += " - ";
    base += query.track;
    if (query.durationMs > 0) base += " (" + std::to_string(query.durationMs / 1000) + "s)";

    std::string safe;
    bool pendingDash = false;
    for (const char raw : base) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (c < 0x80 && std::isalnum(c)) {
            if (pendingDash && !safe.empty()) safe.push_back('-');
            pendingDash = false;
            safe.push_back(static_cast<char>(c));
        } else if (c == '-' || c == '_') {
            if (pendingDash && !safe.empty()) safe.push_back('-');
            pendingDash = false;
            safe.push_back(static_cast<char>(c));
        } else {
            pendingDash = true;
        }
        if (safe.size() >= 80) break;
    }
    if (safe.empty()) safe = "track";

    std::uint32_t hash = 2166136261u;
    for (const char c : lrcLibCacheKey(query)) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 16777619u;
    }
    char suffix[12]{};
    std::snprintf(suffix, sizeof suffix, "-%08x", hash);
    return safe + suffix + ".lrc";
}

// LRC рядом с аудио: <имя трека>.lrc. Для внешних треков без файла — пустой путь.
inline std::filesystem::path lrcLibSidecarPath(const std::filesystem::path& audio) {
    if (audio.empty()) return {};
    std::filesystem::path path = audio;
    path.replace_extension(L".lrc");
    return path;
}

}  // namespace source
}  // namespace slmm
