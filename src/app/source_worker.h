#pragma once

// Фоновый работник источников. Сеть не должна останавливать кадр: интерфейс
// отправляет запрос, а ответ забирает из очереди событий.
//
// В одном потоке живут разбор ссылки, поиск и текст из LRCLIB, в отдельном —
// загрузка треков в кэш: скачивание может идти минутами, и поиск не должен
// его ждать. Прогресс приходит отдельными событиями, поэтому строка
// «downloading 43%» обновляется без блокировки интерфейса.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/music_source.h"
#include "core/net_config.h"

namespace slmm {

struct SourceRequest {
    enum class Kind { Resolve, Search, Lyrics, NetCheck, Download };

    Kind kind = Kind::Search;
    std::uint64_t serial = 0;  // ответ несёт тот же номер: устаревшие отбрасываются
    SourceKind source = SourceKind::SoundCloud;
    std::string text;          // ссылка или поисковый запрос
    SourceTrack track;         // для Lyrics и Download
    std::filesystem::path audioPath;   // куда положить LRC рядом с треком (может быть пустым)
    std::filesystem::path downloadDir; // Download: папка кэша, имя файла выбирает работник
    bool force = false;        // Lyrics: повторить запрос, даже если он уже был
};

struct SourceEvent {
    SourceRequest::Kind kind = SourceRequest::Kind::Search;
    std::uint64_t serial = 0;
    bool ok = false;
    std::string error;
    std::vector<SourceTrack> tracks;
    std::filesystem::path path;  // куда сохранён LRC или скачанный файл
    std::string report;          // отчёт диагностики сети
    // Download: промежуточный прогресс (0–100, -1 — событие не про загрузку) и
    // итоговое состояние последнего события — Ready, Preview, Error или Unavailable.
    int progress = -1;
    DownloadState state = DownloadState::None;
    bool finished = false;  // Download: задание закончилось, ждать больше нечего
};

class SourceWorker {
public:
    // audioCacheDir — папка для скачанного аудио, cacheLimitMb — лимит всего
    // аудиокэша из настроек (0 — без лимита).
    SourceWorker(NetConfig net, SoundCloudConfig soundcloud, LrcLibConfig lrclib,
                 std::filesystem::path lyricsCacheDir, std::filesystem::path audioCacheDir = {},
                 int cacheLimitMb = 0);
    ~SourceWorker();

    SourceWorker(const SourceWorker&) = delete;
    SourceWorker& operator=(const SourceWorker&) = delete;

    void submit(SourceRequest request);
    bool poll(SourceEvent& event);
    void stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace slmm
