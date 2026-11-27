#pragma once

// Абстракция музыкального источника. Конкретные реализации (SoundCloud, Deezer,
// Spotify) появятся в S4–S6; здесь живёт контракт, модель трека и реестр.
// Никакой сети и никаких API-ключей в этом слое нет.

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/source_link.h"

namespace slmm {

// Метаданные трека, пришедшего от внешнего источника. Поля совпадают с тем,
// что потребуется очереди и строке состояния загрузки.
struct SourceTrack {
    SourceKind kind = SourceKind::Unknown;
    std::string id;
    std::string title;
    std::string artist;
    int durationMs = 0;
    bool preview = false;      // 30-секундный превью, а не полный трек
    std::string artworkUrl;
    std::string sourceUrl;     // ссылка для атрибуции в интерфейсе
};

// Состояние загрузки внешнего трека. Preview и MetadataOnly — не ошибки:
// у Spotify звука по API нет вовсе, у Deezer может быть только превью.
enum class DownloadState { None, Queued, Downloading, Ready, Preview, MetadataOnly, Error, Unavailable };

inline std::string_view downloadStateName(DownloadState state) {
    switch (state) {
        case DownloadState::None: return "none";
        case DownloadState::Queued: return "queued";
        case DownloadState::Downloading: return "downloading";
        case DownloadState::Ready: return "ready";
        case DownloadState::Preview: return "preview";
        case DownloadState::MetadataOnly: return "metadata";
        case DownloadState::Error: return "error";
        case DownloadState::Unavailable: return "unavailable";
    }
    return "none";
}

inline bool downloadStateByName(std::string_view name, DownloadState& out) {
    if (name == "none") out = DownloadState::None;
    else if (name == "queued") out = DownloadState::Queued;
    else if (name == "downloading") out = DownloadState::Downloading;
    else if (name == "ready") out = DownloadState::Ready;
    else if (name == "preview") out = DownloadState::Preview;
    else if (name == "metadata") out = DownloadState::MetadataOnly;
    else if (name == "error") out = DownloadState::Error;
    else if (name == "unavailable") out = DownloadState::Unavailable;
    else return false;
    return true;
}

// Параметры поиска: сколько взять и откуда продолжить (next_href у SoundCloud).
struct SourceSearchOptions {
    int limit = 20;
    std::string page;  // пусто — первая страница
};

struct SourceSearchResult {
    std::vector<SourceTrack> tracks;
    std::string nextPage;  // пусто — страниц больше нет
};

// Единый контракт источника. Реальные реализации (S4+) живут в src/source,
// ядро и интерфейс здесь не зависят ни от сети, ни от ключей.
class IMusicSource {
public:
    virtual ~IMusicSource() = default;
    virtual SourceKind kind() const = 0;
    virtual std::string_view name() const = 0;
    virtual bool enabled() const = 0;

    // Ссылка -> один трек или несколько (плейлист/альбом).
    virtual bool resolve(const SourceLink& link, std::vector<SourceTrack>& out, std::string& error) = 0;
    // Поиск с пагинацией.
    virtual bool search(const std::string& query, const SourceSearchOptions& options, SourceSearchResult& out,
                        std::string& error) = 0;
    // Метаданные по id.
    virtual bool trackInfo(const std::string& id, SourceTrack& out, std::string& error) = 0;
    // URL потока/превью и состояние: ready, preview, unavailable.
    virtual bool streamUrl(const SourceTrack& track, std::string& url, DownloadState& state, std::string& error) = 0;
};

struct SourceRegistration {
    SourceKind kind = SourceKind::Unknown;
    std::string name;
    bool enabled = true;
};

// Реестр описаний источников: включение, имя и порядок в интерфейсе. Само
// сетевое получение метаданных в S3 ещё не требуется.
class SourceRegistry {
public:
    void add(SourceKind kind, std::string name, bool enabled) {
        for (SourceRegistration& registration : items_) {
            if (registration.kind != kind) continue;
            registration.name = std::move(name);
            registration.enabled = enabled;
            return;
        }
        items_.push_back({kind, std::move(name), enabled});
    }

    const SourceRegistration* find(SourceKind kind) const {
        for (const SourceRegistration& registration : items_) {
            if (registration.kind == kind) return &registration;
        }
        return nullptr;
    }

    bool anyEnabled() const {
        for (const SourceRegistration& registration : items_) {
            if (registration.enabled) return true;
        }
        return false;
    }

    const std::vector<SourceRegistration>& all() const { return items_; }
    std::size_t size() const { return items_.size(); }

private:
    std::vector<SourceRegistration> items_;
};

inline SourceRegistry makeDefaultSourceRegistry() {
    SourceRegistry registry;
    registry.add(SourceKind::Local, "Локальные файлы", true);
    registry.add(SourceKind::SoundCloud, "SoundCloud", true);
    registry.add(SourceKind::Deezer, "Deezer", true);
    // Spotify по умолчанию выключен: это только метаданные, звука по API нет.
    registry.add(SourceKind::Spotify, "Spotify", false);
    return registry;
}

}  // namespace slmm
