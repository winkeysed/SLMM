#pragma once

// Разбор ссылок на музыкальные платформы. Чистая логика без сети и без windows.h:
// по строке определяем, откуда трек, и вытаскиваем id там, где он есть.
//
// SoundCloud не даёт стабильного числового id в самой ссылке — там идентификатором
// остаётся исходный URL, его потом скармливают /resolve. У Deezer и Spotify id
// лежит прямо в пути, поэтому вытаскиваем его сразу.

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <string>
#include <string_view>

namespace slmm {

enum class SourceKind { Local, SoundCloud, Deezer, Spotify, Unknown };

struct SourceLink {
    SourceKind kind = SourceKind::Unknown;
    std::string id;   // id трека/альбома либо исходная ссылка (у SoundCloud)
    std::string url;  // исходная ссылка без внешних пробелов
};

inline std::string_view sourceKindName(SourceKind kind) {
    switch (kind) {
        case SourceKind::Local: return "local";
        case SourceKind::SoundCloud: return "soundcloud";
        case SourceKind::Deezer: return "deezer";
        case SourceKind::Spotify: return "spotify";
        case SourceKind::Unknown: return "unknown";
    }
    return "unknown";
}

inline bool sourceKindByName(std::string_view name, SourceKind& out) {
    if (name == "local") out = SourceKind::Local;
    else if (name == "soundcloud") out = SourceKind::SoundCloud;
    else if (name == "deezer") out = SourceKind::Deezer;
    else if (name == "spotify") out = SourceKind::Spotify;
    else if (name == "unknown") out = SourceKind::Unknown;
    else return false;
    return true;
}

namespace detail {

inline char sourceLower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

inline std::string sourceLowerCopy(std::string_view value) {
    std::string result(value);
    for (char& c : result) c = sourceLower(c);
    return result;
}

inline std::string_view sourceTrim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    return value;
}

inline bool sourceStartsWith(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (sourceLower(text[i]) != sourceLower(prefix[i])) return false;
    }
    return true;
}

inline bool sourceEndsWith(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) return false;
    return text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// Разбивает http(s)-подобную ссылку или голый «host/path» на хост и путь.
// Возвращает false, если authority пустая (например, «http:///path»).
inline bool splitWebLink(std::string_view text, std::string& host, std::string& path) {
    std::string_view rest = sourceTrim(text);
    const std::size_t mark = rest.find("://");
    if (mark != std::string_view::npos) rest.remove_prefix(mark + 3);
    const std::size_t cut = rest.find_first_of("/?#");
    std::string_view authority = cut == std::string_view::npos ? rest : rest.substr(0, cut);
    path = cut == std::string_view::npos ? std::string() : std::string(rest.substr(cut));

    const std::size_t at = authority.rfind('@');
    if (at != std::string_view::npos) authority.remove_prefix(at + 1);
    if (!authority.empty() && authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) return false;
        host = sourceLowerCopy(authority.substr(1, close - 1));
    } else {
        const std::size_t colon = authority.rfind(':');
        host = sourceLowerCopy(colon == std::string_view::npos ? authority : authority.substr(0, colon));
    }
    if (host.empty()) return false;

    // Ведомые поддомены и www не меняют платформу.
    for (;;) {
        if (host.compare(0, 4, "www.") == 0) host.erase(0, 4);
        else if (host.compare(0, 3, "on.") == 0) host.erase(0, 3);
        else if (host.compare(0, 2, "m.") == 0) host.erase(0, 2);
        else break;
    }
    return !host.empty();
}

// Ищет в пути сегмент «track», «album» и т. п. и возвращает следующий за ним id.
inline std::string idFromPath(std::string_view path, std::initializer_list<std::string_view> markers) {
    std::size_t pos = 0;
    while (pos <= path.size()) {
        std::size_t end = path.find('/', pos);
        if (end == std::string_view::npos) end = path.size();
        const std::string_view segment = path.substr(pos, end - pos);
        const std::string lower = sourceLowerCopy(segment);
        for (const std::string_view marker : markers) {
            if (lower != marker || end >= path.size()) continue;
            const std::size_t idStart = end + 1;
            std::size_t idEnd = path.find('/', idStart);
            if (idEnd == std::string_view::npos) idEnd = path.size();
            std::string_view id = path.substr(idStart, idEnd - idStart);
            const std::size_t cut = id.find_first_of("?#");
            if (cut != std::string_view::npos) id = id.substr(0, cut);
            if (!id.empty()) return std::string(id);
        }
        if (end == path.size()) break;
        pos = end + 1;
    }
    return {};
}

inline bool looksLikeAudioFile(std::string_view value) {
    const std::string lower = sourceLowerCopy(value);
    static constexpr std::string_view extensions[] = {".mp3", ".wav", ".flac", ".m4a", ".ogg", ".aac", ".opus"};
    for (const std::string_view extension : extensions) {
        if (sourceEndsWith(lower, extension)) return true;
    }
    return false;
}

inline bool looksLikeLocalPath(std::string_view value) {
    if (value.find('\\') != std::string_view::npos) return true;  // Windows-путь или UNC
    if (value.size() >= 3 && std::isalpha(static_cast<unsigned char>(value[0])) && value[1] == ':' &&
        (value[2] == '\\' || value[2] == '/')) {
        return true;
    }
    if (value.compare(0, 2, "./") == 0 || value.compare(0, 3, "../") == 0 || value.front() == '/') return true;
    // Голое имя файла без схемы — тоже локальный трек.
    return value.find("://") == std::string_view::npos && looksLikeAudioFile(value);
}

}  // namespace detail

inline SourceLink parseSourceLink(std::string_view text) {
    SourceLink result;
    const std::string_view value = detail::sourceTrim(text);
    if (value.empty()) return result;
    result.url = std::string(value);

    // spotify: — схема без авторитета: spotify:track:ID и spotify:track/ID.
    if (detail::sourceStartsWith(value, "spotify:")) {
        result.kind = SourceKind::Spotify;
        std::string_view rest = value.substr(8);
        const std::size_t cut = rest.find_first_of("?#");
        if (cut != std::string_view::npos) rest = rest.substr(0, cut);
        const std::size_t separator = rest.find_first_of(":/");
        const std::string type = detail::sourceLowerCopy(separator == std::string_view::npos
                                                             ? rest
                                                             : rest.substr(0, separator));
        if (type == "track" || type == "album" || type == "artist" || type == "playlist" || type == "episode" ||
            type == "show") {
            if (separator != std::string_view::npos) result.id = std::string(rest.substr(separator + 1));
        }
        return result;
    }

    std::string host;
    std::string path;
    if (detail::splitWebLink(value, host, path)) {
        if (host == "soundcloud.com") {
            result.kind = SourceKind::SoundCloud;
            result.id = result.url;  // /resolve примет саму ссылку
            return result;
        }
        if (host == "deezer.com") {
            result.kind = SourceKind::Deezer;
            result.id = detail::idFromPath(path, {"track", "album", "playlist"});
            return result;
        }
        if (host == "open.spotify.com") {
            result.kind = SourceKind::Spotify;
            result.id = detail::idFromPath(path, {"track", "album", "artist", "playlist", "episode", "show"});
            return result;
        }
    }

    if (detail::looksLikeLocalPath(value)) {
        result.kind = SourceKind::Local;
        result.id = result.url;
    }
    return result;
}

}  // namespace slmm
