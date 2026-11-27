#pragma once

// Чистый разбор ответов SoundCloud API. Никакой сети и никаких ключей: по JSON
// получаем структурированные данные, а сетевой клиент решает, что с ними делать.
// Формат ответов зафиксирован фикстурами в tests/data/soundcloud/.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"
#include "core/music_source.h"

namespace slmm {
namespace source {

// Поле `access` у трека: playable — полный трек можно достать, preview — только
// 30-секундный отрывок, blocked — страна/лицензия запрещают воспроизведение.
enum class ScAccess { Playable, Preview, Blocked, Unknown };

inline ScAccess scAccessFromString(std::string_view value) {
    if (value == "playable") return ScAccess::Playable;
    if (value == "preview") return ScAccess::Preview;
    if (value == "blocked") return ScAccess::Blocked;
    return ScAccess::Unknown;
}

inline std::string_view scAccessName(ScAccess access) {
    switch (access) {
        case ScAccess::Playable: return "playable";
        case ScAccess::Preview: return "preview";
        case ScAccess::Blocked: return "blocked";
        case ScAccess::Unknown: return "unknown";
    }
    return "unknown";
}

// Код ответа API -> вид ошибки. 401 означает, что токен пора обновить.
enum class ScErrorKind { None, Unauthorized, Forbidden, NotFound, RateLimited, Other };

inline ScErrorKind scErrorKindForStatus(int status) {
    switch (status) {
        case 401: return ScErrorKind::Unauthorized;
        case 403: return ScErrorKind::Forbidden;
        case 404: return ScErrorKind::NotFound;
        case 429: return ScErrorKind::RateLimited;
        default: return status >= 400 ? ScErrorKind::Other : ScErrorKind::None;
    }
}

inline std::string_view scErrorKindName(ScErrorKind kind) {
    switch (kind) {
        case ScErrorKind::None: return "none";
        case ScErrorKind::Unauthorized: return "unauthorized";
        case ScErrorKind::Forbidden: return "forbidden";
        case ScErrorKind::NotFound: return "not_found";
        case ScErrorKind::RateLimited: return "rate_limited";
        case ScErrorKind::Other: return "other";
    }
    return "other";
}

// Токен OAuth. expiresAtMs — абсолютный момент вUnix-миллисекундах.
struct ScTokens {
    std::string accessToken;
    std::string refreshToken;
    std::string tokenType = "Bearer";
    std::string scope;
    long long expiresAtMs = 0;  // 0 — срок действия неизвестен
};

inline long long currentUnixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// Токен годен, если до конца.rest ещё больше skewMs (запас на сетевую задержку).
inline bool scTokenValid(const ScTokens& tokens, long long nowMs, long long skewMs = 60000) {
    if (tokens.accessToken.empty()) return false;
    if (tokens.expiresAtMs <= 0) return true;  // срок не объявлен — считаем годным
    return tokens.expiresAtMs > nowMs + skewMs;
}

// Все треки SoundCloud приходят одним набором полей; держим его целиком.
struct ScTrackInfo {
    std::string id;
    std::string title;
    std::string artist;
    std::string permalinkUrl;
    std::string artworkUrl;
    std::string streamUrl;
    std::string previewUrl;
    long long durationMs = 0;
    ScAccess access = ScAccess::Unknown;
    bool downloadable = false;

    SourceTrack toSourceTrack() const {
        SourceTrack track;
        track.kind = SourceKind::SoundCloud;
        track.id = id;
        track.title = title;
        track.artist = artist;
        track.durationMs = durationMs > 0 && durationMs <= 2147483647LL ? static_cast<int>(durationMs) : 0;
        track.preview = access == ScAccess::Preview;
        track.artworkUrl = artworkUrl;
        track.sourceUrl = permalinkUrl;  // атрибуция: ссылка на страницу трека
        return track;
    }
};

// downloadState, который следует выставить пункту очереди для такого доступа.
inline DownloadState downloadStateForAccess(ScAccess access) {
    switch (access) {
        case ScAccess::Playable: return DownloadState::Queued;
        case ScAccess::Preview: return DownloadState::Preview;
        case ScAccess::Blocked: return DownloadState::Unavailable;
        case ScAccess::Unknown: return DownloadState::MetadataOnly;
    }
    return DownloadState::MetadataOnly;
}

// Атрибуция по правилам SoundCloud: исполнитель, пометка платформы и ссылка.
inline std::string scAttributionLine(const SourceTrack& track) {
    std::string line = track.artist;
    if (!track.title.empty()) {
        if (!line.empty()) line += " — ";
        line += track.title;
    }
    if (!line.empty()) line += " · ";
    line += "SoundCloud";
    if (!track.sourceUrl.empty()) line += " · " + track.sourceUrl;
    return line;
}

namespace detail {

inline std::string scString(const JsonValue& object, std::string_view key) {
    const JsonValue* value = object.find(key);
    return value && value->type == JsonType::String ? value->text : std::string();
}

inline std::string scNestedString(const JsonValue& object, std::string_view parent, std::string_view child) {
    const JsonValue* value = object.find(parent);
    if (!value || value->type != JsonType::Object) return {};
    return scString(*value, child);
}

inline long long scInt(const JsonValue& object, std::string_view key, long long fallback = 0) {
    const JsonValue* value = object.find(key);
    if (!value || value->type != JsonType::Number) return fallback;
    // Временны́е метки в миллисекундах ~1.8e12, поэтому предел шире,
    // чем у обычных целых настроек.
    return static_cast<long long>(std::llround(std::clamp(value->number, -9.0e15, 9.0e15)));
}

inline bool scBool(const JsonValue& object, std::string_view key) {
    const JsonValue* value = object.find(key);
    return value && value->type == JsonType::Bool && value->boolean;
}

// Аватары и обложки приходят массивом URL разного размера; берём последний
// (обычно самый большой) либо `artwork_url` у трека.
inline std::string scNestedArtwork(const JsonValue& object, std::string_view key) {
    const JsonValue* value = object.find(key);
    if (!value) return {};
    if (value->type == JsonType::String) return value->text;
    if (value->type == JsonType::Array && !value->items.empty()) {
        for (auto it = value->items.rbegin(); it != value->items.rend(); ++it) {
            if (it->type == JsonType::String && !it->text.empty()) return it->text;
        }
    }
    return {};
}

inline bool scTrackObject(const JsonValue& object, ScTrackInfo& out, std::string& error) {
    if (object.type != JsonType::Object) {
        error = "трек в ответе API — не объект";
        return false;
    }
    out.id = std::to_string(scInt(object, "id"));
    if (const JsonValue* id = object.find("id"); id && id->type == JsonType::String && !id->text.empty()) {
        out.id = id->text;
    }
    if (out.id.empty() || out.id == "0") {
        error = "у трека нет id";
        return false;
    }
    out.title = scString(object, "title");
    out.artist = scNestedString(object, "user", "username");
    if (out.artist.empty()) out.artist = scNestedString(object, "publisher_metadata", "artist");
    out.permalinkUrl = scString(object, "permalink_url");
    out.artworkUrl = scNestedArtwork(object, "artwork_url");
    out.streamUrl = scString(object, "stream_url");
    out.previewUrl = scString(object, "preview_url");
    out.durationMs = scInt(object, "duration");
    out.access = scAccessFromString(scString(object, "access"));
    out.downloadable = scBool(object, "downloadable") || scBool(object, "has_downloads_left");
    return true;
}

}  // namespace detail

inline bool parseScTrackResponse(std::string_view text, ScTrackInfo& out, std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    return detail::scTrackObject(root, out, error);
}

inline bool parseScSearchResponse(std::string_view text, std::vector<ScTrackInfo>& out, std::string& nextHref,
                                  std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (root.type != JsonType::Object) {
        error = "ответ поиска — не объект";
        return false;
    }
    nextHref = detail::scString(root, "next_href");
    const JsonValue* collection = root.find("collection");
    if (!collection || collection->type != JsonType::Array) {
        error = "в ответе поиска нет collection";
        return false;
    }
    for (const JsonValue& item : collection->items) {
        ScTrackInfo track;
        // Пропускаем битые записи, но не роняем весь поиск.
        if (detail::scTrackObject(item, track, error)) out.push_back(std::move(track));
    }
    return true;
}

// /resolve может вернуть трек, плейлист (массив tracks) или альбом. Сводим
// всё к списку треков, чтобы плейлист добавлялся в очередь целиком.
inline bool parseScResolveResponse(std::string_view text, std::vector<ScTrackInfo>& out, std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (root.type != JsonType::Object) {
        error = "ответ resolve — не объект";
        return false;
    }
    for (const char* key : {"collection", "tracks"}) {
        if (const JsonValue* list = root.find(key); list && list->type == JsonType::Array) {
            for (const JsonValue& item : list->items) {
                ScTrackInfo track;
                if (detail::scTrackObject(item, track, error)) out.push_back(std::move(track));
            }
            return true;
        }
    }
    ScTrackInfo track;
    if (!detail::scTrackObject(root, track, error)) return false;
    out.push_back(std::move(track));
    return true;
}

inline bool parseScStreamResponse(std::string_view text, std::string& location, std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (root.type != JsonType::Object) {
        error = "ответ стрима — не объект";
        return false;
    }
    location = detail::scString(root, "location");
    if (location.empty()) location = detail::scString(root, "redirect_uri");
    // api-v2 отдаёт подписанный адрес сразу полем url.
    if (location.empty()) location = detail::scString(root, "url");
    if (location.empty()) {
        error = "у стрима нет подписанного URL";
        return false;
    }
    return true;
}

inline bool parseScTokenResponse(std::string_view text, ScTokens& out, long long nowMs, std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (root.type != JsonType::Object) {
        error = "ответ токена — не объект";
        return false;
    }
    out.accessToken = detail::scString(root, "access_token");
    out.refreshToken = detail::scString(root, "refresh_token");
    out.scope = detail::scString(root, "scope");
    const std::string type = detail::scString(root, "token_type");
    if (!type.empty()) out.tokenType = type;
    const long long expiresIn = detail::scInt(root, "expires_in");
    out.expiresAtMs = expiresIn > 0 ? nowMs + expiresIn * 1000 : 0;
    if (out.accessToken.empty()) {
        error = "в ответе нет access_token";
        return false;
    }
    return true;
}

// Тело ошибки: SoundCloud присылает {"message": "...", "error": "..."}.
inline std::string parseScErrorMessage(std::string_view text) {
    JsonValue root;
    std::string error;
    if (!parseJson(text, root, error) || root.type != JsonType::Object) return {};
    std::string message = detail::scString(root, "message");
    if (message.empty()) message = detail::scString(root, "error");
    if (message.empty()) message = detail::scString(root, "error_description");
    return message;
}

// Сериализация токенов в отдельный файл секретов (не в config.json).
inline std::string writeScTokens(const ScTokens& tokens) {
    JsonValue root = JsonValue::makeObject();
    root.set("access_token", JsonValue::makeString(tokens.accessToken));
    root.set("refresh_token", JsonValue::makeString(tokens.refreshToken));
    root.set("token_type", JsonValue::makeString(tokens.tokenType));
    root.set("scope", JsonValue::makeString(tokens.scope));
    root.set("expires_at_ms", JsonValue::makeNumber(static_cast<double>(tokens.expiresAtMs)));
    return slmm::writeJson(root);
}

inline bool readScTokens(std::string_view text, ScTokens& out, std::string& error) {
    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (root.type != JsonType::Object) {
        error = "файл токенов — не объект";
        return false;
    }
    out.accessToken = detail::scString(root, "access_token");
    out.refreshToken = detail::scString(root, "refresh_token");
    const std::string type = detail::scString(root, "token_type");
    if (!type.empty()) out.tokenType = type;
    out.scope = detail::scString(root, "scope");
    out.expiresAtMs = detail::scInt(root, "expires_at_ms");
    return true;
}

}  // namespace source
}  // namespace slmm
