#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <windows.h>
#include <shellapi.h>

#include "app/net_check.h"
#include "app/source_worker.h"
#include "app/version.h"
#include "audio/mci_player.h"
#include "core/art.h"
#include "core/cache.h"
#include "core/config.h"
#include "core/log.h"
#include "core/lyrics.h"
#include "core/options.h"
#include "core/queue.h"
#include "core/source_link.h"
#include "core/text.h"
#include "core/tracks.h"
#include "platform/win_files.h"
#include "source/lrclib_api.h"
#include "ui/canvas.h"
#include "ui/screen.h"
#include "ui/terminal.h"

namespace fs = std::filesystem;

namespace {

using slmm::AppState;
using slmm::AsciiArt;
using slmm::AudioPlayer;
using slmm::Canvas;
using slmm::Config;
using slmm::formatTime;
using slmm::Logger;
using slmm::Options;
using slmm::RenderCache;
using slmm::Terminal;

using Clock = std::chrono::steady_clock;

constexpr int kFrameDelayMs = 60;
constexpr int kResumeGapMs = 1500;
// Живые папки проверяются не каждый кадр: файловая система опрашивается раз в
// секунду, этого хватает, чтобы положенный трек появился на глазах.
constexpr int kWatchIntervalMs = 1000;
constexpr int kDemoDurationMs = 275000;
constexpr int kSaveIntervalSec = 20;

// ---------------------------------------------------------------------------
// Файлы и запуск
// ---------------------------------------------------------------------------

fs::path executableDirectory() {
    std::wstring buffer(MAX_PATH, L'\0');
    while (true) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return fs::current_path();
        if (length < buffer.size()) {
            buffer.resize(length);
            return fs::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

// Пути в программе — UTF-8: и из настроек, и из командной строки, где argv
// приводится к UTF-8 в platform_win.
fs::path pathFromUtf8(const std::string& text) {
    if (text.empty()) return {};
    return fs::path(slmm::utf8ToWide(text));
}

std::string utf8FromPath(const fs::path& path) { return slmm::wideToUtf8(path.wstring()); }

std::string absoluteUtf8(const fs::path& path) {
    std::error_code code;
    const fs::path absolute = fs::absolute(path, code);
    return utf8FromPath(code ? path : absolute);
}

// Относительные пути в настройках считаются от папки программы: там же лежат
// арт и текст по умолчанию.
fs::path resolveConfigured(const fs::path& base, const std::string& value) {
    if (value.empty()) return {};
    fs::path path = pathFromUtf8(value);
    if (path.is_relative()) path = base / path;
    return path;
}

// Сдвиг текста хранится по пути трека. Уже сохранённый ключ переиспользуется
// даже при другом регистре: иначе один трек получил бы две записи и потерял сдвиг.
std::string lyricsOffsetKey(const std::map<std::string, int>& offsets, const std::string& track) {
    if (offsets.find(track) != offsets.end()) return track;
    for (const auto& entry : offsets) {
        if (slmm::samePath(entry.first, track)) return entry.first;
    }
    return track;
}

// Куда писать отредактированные таймкоды: рядом с треком, чтобы не затирать
// исходный LRC из assets; в демо-режиме — рядом с загруженным текстом.
fs::path lyricsSavePath(const fs::path& audio, const fs::path& lyrics) {
    if (!audio.empty()) {
        fs::path path = audio;
        path.replace_extension(L".lrc");
        return path;
    }
    if (!lyrics.empty()) {
        fs::path path = lyrics;
        path.replace_extension(L"-edited.lrc");
        return path;
    }
    return {};
}

// Ключ пункта очереди: источник и id. По нему ищется дубль при добавлении и
// запоминается, что для трека уже есть текст.
std::string itemKey(const slmm::QueueItem& item) {
    return std::string(slmm::sourceKindName(item.source)) + ":" + item.id;
}

// Метаданные пункта очереди для LRCLIB и строки транспорта. Название и
// исполнитель берутся из очереди: у внешнего трека файла с именем нет.
std::string itemTitle(const slmm::QueueItem& item) {
    if (!item.title.empty()) return item.title;
    if (slmm::isLocalItem(item)) return slmm::trackInfoFromPath(item.id).title;
    return item.id;
}

std::string itemArtist(const slmm::QueueItem& item) {
    if (!item.artist.empty()) return item.artist;
    return slmm::isLocalItem(item) ? slmm::trackInfoFromPath(item.id).artist : std::string();
}

slmm::QueueItem queueItemFromSource(const slmm::SourceTrack& track, bool preview) {
    slmm::QueueItem item;
    item.source = track.kind;
    item.id = track.id;
    item.title = track.title;
    item.artist = track.artist;
    item.durationMs = track.durationMs;
    item.sourceUrl = track.sourceUrl;
    item.preview = preview;
    if (track.kind == slmm::SourceKind::Local) {
        item.state = slmm::DownloadState::Ready;
    } else if (preview) {
        item.state = slmm::DownloadState::Preview;
    } else {
        item.state = slmm::DownloadState::Queued;
    }
    return item;
}

slmm::SourceTrack itemAsTrack(const slmm::QueueItem& item) {
    slmm::SourceTrack track;
    track.kind = item.source;
    track.id = item.id;
    track.title = itemTitle(item);
    track.artist = itemArtist(item);
    track.durationMs = item.durationMs;
    track.preview = item.preview;
    track.sourceUrl = item.sourceUrl;
    return track;
}

// Открыть ссылку в браузере или в официальном клиенте (spotify:...). Возвращает
// пустую строку при успехе и текст ошибки, если Windows не смогла запустить.
std::string openInShell(const std::string& url) {
    if (url.empty()) return "empty link";
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", slmm::utf8ToWide(url).c_str(), nullptr, nullptr,
                                           SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) return "Windows cannot open the link";
    return {};
}

std::string trimCopy(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t')) ++begin;
    std::size_t end = text.size();
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
    return std::string(text.substr(begin, end - begin));
}

// Поиск по очереди без учёта регистра для ASCII. Кириллица сравнивается как
// есть: в S8 этого достаточно, а лишняя таблица Unicode тут не нужна.
bool containsFold(std::string_view text, std::string_view query) {
    if (query.empty()) return true;
    auto fold = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
    if (query.size() > text.size()) return false;
    for (std::size_t start = 0; start + query.size() <= text.size(); ++start) {
        bool match = true;
        for (std::size_t index = 0; index < query.size(); ++index) {
            if (fold(text[start + index]) != fold(query[index])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

// Треки папки: только аудио, по имени файла. Если папки нет, список пустой —
// на экране вместо названия остаются точки. quiet — повторное чтение живой
// папки: там журнал пишется только при изменении состава.
slmm::TrackList scanMusic(const fs::path& directory, Logger& logger, bool quiet = false) {
    std::error_code code;
    if (!fs::is_directory(directory, code)) return {};

    slmm::TrackList tracks;
    for (const auto& entry : fs::directory_iterator(directory, code)) {
        if (!entry.is_regular_file()) continue;
        const std::string path = utf8FromPath(entry.path());
        if (!slmm::hasAudioExtension(path)) continue;
        tracks.push_back(absoluteUtf8(path));
    }
    slmm::sortTracksByFileName(tracks);
    if (!quiet && logger.enabled()) {
        logger.info("треков в " + utf8FromPath(directory) + ": " + std::to_string(tracks.size()));
    }
    return tracks;
}

// Текст к треку: явно заданный файл важнее всего, затем assets\synced с тем же
// именем, что у аудио, затем LRC рядом с треком — его записывает редактор.
fs::path lyricsForTrack(const fs::path& audio, const fs::path& configured, const fs::path& syncedDirectory) {
    if (!configured.empty()) return configured;
    if (audio.empty()) return {};

    if (!syncedDirectory.empty()) {
        for (const wchar_t* extension : {L".lrc", L".txt"}) {
            fs::path candidate = syncedDirectory / audio.filename();
            candidate.replace_extension(extension);
            if (slmm::fileExists(candidate)) return candidate;
        }
    }

    fs::path beside = audio;
    beside.replace_extension(L".lrc");
    return slmm::fileExists(beside) ? beside : fs::path{};
}

void printUsage(const fs::path& base, const fs::path& configPath, const fs::path& logPath, const fs::path& artPath,
                const fs::path& musicPath, const fs::path& syncedPath) {
    std::cout << "SLMM terminal player " << SLMM_VERSION_TEXT << "\n\n"
              << "Files:\n"
              << "  program   " << base.string() << "\n"
              << "  music     " << musicPath.string() << " (.mp3/.wav, sorted by file name)\n"
              << "  lyrics    " << syncedPath.string() << "\\<track name>.lrc\n"
              << "  art       " << artPath.string() << "\n"
              << "  settings  " << configPath.string() << "\n"
              << "  log       " << logPath.string() << "\n\n"
              << "Usage:\n"
              << "  slmm.exe [audio-file] [--art file] [--lyrics file] [--theme name] [--fresh] [--no-save] [--config file]\n"
              << "  slmm.exe --demo\n"
              << "  slmm.exe --themes\n"
              << "  slmm.exe --net-check [--proxy url | --warp-proxy [--warp-port N]]\n"
               << "  slmm.exe --help\n\n"
              << "Flags:\n"
              << "  --fresh          start from the beginning, ignore the saved position\n"
              << "  --no-save        do not write settings on exit\n"
              << "  --theme name     theme for this run, see --themes\n"
              << "  --themes         list the built-in themes\n"
              << "  --config file    use another settings file\n"
               << "  --proxy url      http://host:port, socks5://host:port or empty for direct\n"
               << "  --warp-proxy     preset: http://127.0.0.1:40000 (WARP Local proxy)\n"
               << "  --warp-port N    port for the WARP preset (1-65535)\n"
               << "  --net-check      check direct and proxied access, then exit\n\n"
              << "Controls: Space, LEFT/RIGHT, [ ], 1-9 jump, M, L, R, N/P track, Tab queue, Enter play, H help, Q\n"
              << "Queue:    UP/DOWN, PgUp/PgDn, Home/End; mouse: art pause, seek bar, volume bar, wheel\n"
              << "Lyrics:   , . offset 0.1s, < > 1s, \\ reset, T view, PgUp/PgDn lines, E editor\n"
              << "Look:     K theme, B bar characters, V layout, C center, Z/Shift+Z cover scale\n"
              << "Sources:  A add, G search, Shift+S filter, 0 sources, X service, Y lyrics, W cache, F downloads\n"
              << "Repo:     " << SLMM_REPOSITORY << "\n";
}

}  // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);

    const fs::path base = executableDirectory();
    const std::vector<std::string> args = slmm::commandLineArguments();

    Options options;
    std::string error;
    if (!slmm::parseOptions(args, options, error)) {
        std::cerr << "Ошибка: " << error << '\n';
        return 2;
    }

    // Настройки лежат в assets рядом с программой: папку можно перенести целиком,
    // и состояние не зависит от профиля пользователя. Журнал остаётся в профиле,
    // чтобы не засорять assets при каждом запуске.
    const fs::path assetsDir = base / "assets";
    const fs::path appData = slmm::appDataDirectory();

    fs::path configPath = pathFromUtf8(options.config);
    if (configPath.empty()) configPath = assetsDir / "config.json";

    // Старый файл из %APPDATA%\SlMM читается один раз, если в assets настроек ещё
    // нет: обновление не должно сбрасывать громкость, позицию и оформление.
    fs::path legacyConfigPath;
    if (options.config.empty() && !slmm::fileExists(configPath) && !appData.empty()) {
        const fs::path candidate = appData / "config.json";
        if (slmm::fileExists(candidate)) legacyConfigPath = candidate;
    }

    fs::path logPath = base / "slmm.log";
    if (!appData.empty() && slmm::ensureDirectory(appData)) logPath = appData / "slmm.log";

    const fs::path defaultArt = assetsDir / "ascii-art.txt";
    const fs::path defaultMusic = assetsDir / "music";
    const fs::path defaultSynced = assetsDir / "synced";

    if (options.help) {
        printUsage(base, configPath, logPath, defaultArt, defaultMusic, defaultSynced);
        return 0;
    }
    if (options.themes) {
        std::cout << "Themes:";
        for (int index = 0; index < slmm::kThemeCount; ++index) std::cout << ' ' << slmm::themeName(index);
        std::cout << "\n";
        return 0;
    }

    Logger logger;
    logger.open(logPath);
    logger.info("запуск SLMM");

    try {
        // Настройки читаются до открытия трека: из них берутся громкость, пути
        // и решение, продолжать ли с прошлой позиции.
        Config config;
        std::string configText;
        bool configBroken = false;
        bool configFound = slmm::readFile(configPath, configText);
        bool configFromLegacy = false;
        if (!configFound && !legacyConfigPath.empty() && slmm::readFile(legacyConfigPath, configText)) {
            configFound = true;
            configFromLegacy = true;
            logger.info("настройки перенесены из " + utf8FromPath(legacyConfigPath));
        }
        if (configFound) {
            std::string configError;
            if (slmm::parseConfig(configText, config, configError)) {
                logger.info("настройки загружены: громкость " + std::to_string(config.volume) +
                            (config.resume ? ", продолжение включено" : ", старт с начала"));
                if (config.version > slmm::kConfigVersion) {
                    logger.warning("настройки новее программы (версия " + std::to_string(config.version) +
                                   "), файл не будет перезаписан");
                }
            } else if (configFromLegacy) {
                // Старый файл в профиле не трогаем, но и не блокируем запись в
                // assets: испорченный профиль не должен мешать новым настройкам.
                logger.warning("старые настройки не разобраны (" + configError + "), взяты значения по умолчанию");
            } else {
                // Файл мог испортить пользователь: он важнее, чем автоматическое
                // восстановление, поэтому дальше он не перезаписывается.
                configBroken = true;
                logger.warning("настройки не разобраны (" + configError + "), файл не будет перезаписан");
            }
        } else {
            logger.info("настроек пока нет: " + utf8FromPath(configPath));
        }

        // Чужой (более новый или испорченный) файл не трогаем, иначе потеряются его данные.
        bool saveEnabled = !options.noSave && !configBroken && config.version <= slmm::kConfigVersion;

        // Перенесённые из профиля настройки сразу закрепляем в assets: иначе файл
        // появился бы только после первого изменения, а до тех пор читался бы старый.
        if (configFromLegacy && saveEnabled && slmm::ensureDirectory(configPath.parent_path())) {
            std::string writeError;
            if (!slmm::writeFileAtomic(configPath, slmm::writeConfig(config), &writeError)) {
                logger.warning("перенос настроек не удался: " + writeError);
            }
        }

        // Пресета WARP и ручной адрес — это изменение настройки net.proxy.
        // Применяется до диагностики и закрепляется в конфиге, чтобы не
        // приходилось повторять флаг при каждом запуске.
        if (options.proxySet) {
            config.net.proxy = options.proxy;
            if (saveEnabled) {
                std::string writeError;
                if (slmm::ensureDirectory(configPath.parent_path()) &&
                    slmm::writeFileAtomic(configPath, slmm::writeConfig(config), &writeError)) {
                    logger.info("прокси в настройках: " +
                                (config.net.proxy.empty() ? std::string("прямое соединение") : config.net.proxy));
                } else {
                    logger.warning("прокси не сохранён в настройках: " + writeError);
                }
            }
        }

        if (options.netCheck) {
            slmm::NetCheckResult check;
            std::string checkError;
            if (!slmm::runNetCheck(config.net, check, checkError)) {
                std::cerr << "Ошибка: " << checkError << '\n';
                logger.warning("диагностика сети не запустилась: " + checkError);
                return 2;
            }
            const std::string report = slmm::formatNetCheck(check);
            std::cout << report;
            logger.info("диагностика сети:\n" + report);
            return 0;
        }

        fs::path artPath = pathFromUtf8(options.art);
        if (artPath.empty()) artPath = resolveConfigured(base, config.art);
        if (artPath.empty()) artPath = defaultArt;

        // Явно заданный текст перекрывает поиск по имени трека: так работал `--lyrics`.
        fs::path configuredLyrics = pathFromUtf8(options.lyrics);
        if (configuredLyrics.empty()) configuredLyrics = resolveConfigured(base, config.lyrics);

        fs::path musicDir = resolveConfigured(base, config.music);
        if (musicDir.empty()) musicDir = defaultMusic;

        // В настройках может стоять и файл, и папка: файл — список из одного трека.
        std::error_code musicCode;
        const bool musicIsFolder = fs::is_directory(musicDir, musicCode);
        slmm::TrackList tracks;
        if (fs::is_regular_file(musicDir, musicCode)) tracks.push_back(absoluteUtf8(musicDir));
        else if (musicIsFolder) tracks = scanMusic(musicDir, logger);

        // Очередь переживает перезапуск вместе с внешними треками и становится
        // главным списком: файл и внешний трек лежат в нём на равных. При этом
        // папка музыки проверяется каждый запуск — новый файл дописывается в
        // конец, а не теряется из-за непустой очереди из настроек.
        slmm::Queue queue = config.queue;
        // Один код на запуск и на живое чтение папки: трек, положенный в music
        // при работающем плеере, добавляется тем же правилом, что и при старте.
        auto addFolderTracks = [&queue](const slmm::TrackList& found) {
            return slmm::addMissingLocalFiles(
                queue, found,
                [](const std::string& left, const std::string& right) { return slmm::samePath(left, right); },
                [](const std::string& path) {
                    const slmm::TrackInfo info = slmm::trackInfoFromPath(path);
                    return slmm::localQueueItem(path, info.title, info.artist);
                });
        };
        addFolderTracks(tracks);
        for (slmm::QueueItem& item : queue.items()) {
            if (slmm::isLocalItem(item)) {
                item.state = slmm::DownloadState::Ready;
                if (item.title.empty()) {
                    const slmm::TrackInfo info = slmm::trackInfoFromPath(item.id);
                    item.title = info.title;
                    item.artist = info.artist;
                }
                continue;
            }
            // Внешний пункт после перезапуска: загрузка не могла пережить выход,
            // поэтому «downloading» снова становится «queued», а пропавший из
            // кэша файл — причиной скачать трек заново.
            if (item.state == slmm::DownloadState::Downloading) {
                item.state = slmm::DownloadState::Queued;
                item.progress = 0;
            }
            if (!item.path.empty() && !slmm::fileExists(pathFromUtf8(item.path))) item.path.clear();
            if (item.path.empty() && (item.state == slmm::DownloadState::Ready || item.state == slmm::DownloadState::Error)) {
                item.state = slmm::DownloadState::Queued;
                item.error.clear();
            }
        }

        // Первый трек: аргумент командной строки, затем сохранённый путь,
        // затем курсор очереди, затем первый пункт.
        std::string requested;
        bool requestedExplicit = false;
        if (!options.audio.empty()) {
            requested = absoluteUtf8(pathFromUtf8(options.audio));
            requestedExplicit = true;
        } else if (!config.track.empty()) {
            requested = config.track;
        }

        int trackIndex = -1;
        if (!requested.empty()) {
            for (std::size_t index = 0; index < queue.items().size(); ++index) {
                const slmm::QueueItem& item = queue.items()[index];
                const bool match = slmm::isLocalItem(item) ? slmm::samePath(item.id, requested) : item.id == requested;
                if (match) {
                    trackIndex = static_cast<int>(index);
                    break;
                }
            }
        }
        if (trackIndex < 0 && requestedExplicit) {
            // Файл вне очереди: открываем его как локальный пункт.
            const slmm::TrackInfo info = slmm::trackInfoFromPath(requested);
            queue.add(slmm::localQueueItem(requested, info.title, info.artist));
            trackIndex = queue.size() - 1;
        }
        if (trackIndex < 0) trackIndex = queue.selected();
        if (trackIndex < 0 && !queue.empty()) trackIndex = 0;
        if (trackIndex < 0 && !options.demo) {
            printUsage(base, configPath, logPath, artPath, musicDir, defaultSynced);
            return 0;
        }
        queue.select(trackIndex);

        // Кэш: тексты LRCLIB и скачанное аудио лежат в разных подпапках, чтобы
        // очистка одного не задевала другое.
        const fs::path cacheRoot = config.net.cacheDir.empty()
                                       ? (appData.empty() ? base / "cache" : appData / "cache")
                                       : resolveConfigured(base, config.net.cacheDir);
        const fs::path lyricsCacheDir = cacheRoot / "lyrics";
        const fs::path audioCacheRoot = cacheRoot / "audio";

        // Сеть живёт в отдельном потоке: кадр не ждёт SoundCloud и LRCLIB.
        std::uint64_t requestSerial = 0;  // общий счётчик: номера не пересекаются между экранами
        std::uint64_t addSerial = 0;
        std::uint64_t searchSerial = 0;
        std::uint64_t lyricsSerial = 0;
        std::uint64_t netSerial = 0;
        std::map<std::uint64_t, int> lyricsJobs;
        std::string activeSearchQuery;
        std::string activeAddQuery;
        slmm::SourceKind activeSearchFilter = slmm::SourceKind::Unknown;
        std::vector<slmm::SearchHit> localSearchHits;

        auto makeWorker = [&]() {
            return std::make_unique<slmm::SourceWorker>(config.net, config.soundcloud, config.lrclib,
                                                        lyricsCacheDir, audioCacheRoot, config.net.cacheLimitMb);
        };
        auto worker = makeWorker();
        auto resetWorker = [&]() {
            worker->stop();
            worker = makeWorker();
        };

        AppState state;
        state.visibleLines = slmm::clampVisibleLyricLines(config.lyricsLines);
        {
            slmm::LyricsMode mode = slmm::LyricsMode::Normal;
            if (slmm::parseLyricsMode(config.lyricsMode, mode)) state.lyricsMode = mode;
        }
        // Оформление: тема из настроек, но `--theme` важнее файла.
        state.theme = options.theme.empty() ? slmm::themeIndexByName(config.theme, 0)
                                            : slmm::themeIndexByName(options.theme, 0);
        {
            slmm::LayoutMode layout = slmm::LayoutMode::Normal;
            if (slmm::layoutModeByName(config.layoutMode, layout)) state.layoutMode = layout;
        }
        {
            slmm::BarStyle bars = slmm::BarStyle::Blocks;
            if (slmm::barStyleByIndex(config.barStyle, bars)) state.barStyle = bars;
        }
        state.artScale = slmm::clampArtScale(config.artScale);
        state.artSpeed = slmm::clampArtSpeed(config.artSpeed);
        state.center = config.center;
        if (!options.theme.empty() && slmm::themeIndexByName(options.theme, -1) < 0) {
            logger.warning("тема не найдена, взята по умолчанию: " + options.theme);
        }

        // ------------------------------------------------------------------
        // S9: скачивание внешних треков в кэш
        // ------------------------------------------------------------------
        // Пока задание живо, повтор того же пункта не нужен: ключ пункта —
        // номер запроса, а по номеру ответа находится сам пункт. Индекс не
        // годится: очередь можно переставить, а событие придёт позже.
        std::map<std::string, std::uint64_t> downloadSerials;  // ключ пункта -> номер задания
        std::map<std::uint64_t, std::string> downloadKeys;     // номер задания -> ключ пункта

        auto indexByKey = [&](const std::string& key) {
            for (std::size_t index = 0; index < queue.items().size(); ++index) {
                if (itemKey(queue.items()[index]) == key) return static_cast<int>(index);
            }
            return -1;
        };

        // quiet — автоматический запуск: не перебивать сообщение экрана.
        auto queueDownload = [&](int index, bool quiet) {
            if (index < 0 || index >= queue.size()) return false;
            slmm::QueueItem& item = queue.items()[static_cast<std::size_t>(index)];
            if (!slmm::isExternalItem(item)) return false;
            if (item.source == slmm::SourceKind::Spotify) {
                if (!quiet) state.notice = "Spotify has metadata only: there is no audio to download";
                return false;
            }
            const std::string key = itemKey(item);
            if (downloadSerials.count(key) > 0) {
                if (!quiet) state.notice = "Already downloading: " + itemTitle(item);
                return false;
            }
            if (!item.path.empty() && slmm::fileExists(pathFromUtf8(item.path))) return false;

            // Расширение знает только ответ сервера, поэтому папку передаём,
            // а имя файла выбирает работник и возвращает его в событии.
            item.path.clear();
            item.state = slmm::DownloadState::Queued;
            item.progress = 0;
            item.error.clear();

            slmm::SourceRequest request;
            request.kind = slmm::SourceRequest::Kind::Download;
            request.serial = ++requestSerial;
            request.source = item.source;
            request.track = itemAsTrack(item);
            request.downloadDir = audioCacheRoot / std::string(slmm::cacheSourceFolder(item.source));
            downloadSerials[key] = request.serial;
            downloadKeys[request.serial] = key;
            worker->submit(request);
            if (!quiet) state.notice = "Downloading " + itemTitle(item);
            return true;
        };

        // Всё, что стоит в очереди на загрузку, докачивается после запуска:
        // прерванная загрузка не должна требовать ручного повтора.
        auto resumeDownloads = [&]() {
            for (int index = 0; index < queue.size(); ++index) {
                const slmm::QueueItem& item = queue.items()[static_cast<std::size_t>(index)];
                if (!slmm::isExternalItem(item) || item.source == slmm::SourceKind::Spotify) continue;
                if (item.state != slmm::DownloadState::Queued && item.state != slmm::DownloadState::Downloading &&
                    item.state != slmm::DownloadState::Preview) {
                    continue;
                }
                queueDownload(index, true);
            }
        };

        // Знание «есть ли текст» проверяется один раз на пункт: в кадре нельзя
        // дёргать файловую систему на каждую строку очереди.
        std::map<std::string, bool> lrcKnown;
        auto itemHasLyrics = [&](const slmm::QueueItem& item) {
            const std::string key = itemKey(item);
            const auto known = lrcKnown.find(key);
            if (known != lrcKnown.end()) return known->second;
            bool found = false;
            if (slmm::isLocalItem(item)) {
                found = !lyricsForTrack(pathFromUtf8(item.id), configuredLyrics, defaultSynced).empty();
            } else {
                const slmm::SourceTrack track = itemAsTrack(item);
                const slmm::source::LrcLibQuery query{track.artist, track.title, std::string(), track.durationMs};
                found = slmm::fileExists(lyricsCacheDir / slmm::source::lrcLibCacheFileName(query));
            }
            lrcKnown[key] = found;
            return found;
        };

        // Очередь на экране — только видимые поля: пути и открытие файлов
        // остаются здесь, поэтому экран ничего не знает про папку музыки.
        auto refreshPlaylist = [&]() {
            state.playlist.clear();
            state.playlist.reserve(queue.items().size());
            for (const slmm::QueueItem& item : queue.items()) {
                slmm::PlaylistItem view;
                view.title = itemTitle(item);
                view.artist = itemArtist(item);
                view.badge = std::string(slmm::queueBadge(item.source));
                view.status = slmm::queueStatusText(item);
                view.lrc = itemHasLyrics(item);
                view.external = slmm::isExternalItem(item);
                state.playlist.push_back(std::move(view));
            }
            state.track.count = queue.size();
        };
        refreshPlaylist();
        // Прерванные и новые загрузки продолжаются сами: очередь — это и есть
        // список того, что должно оказаться в кэше.
        resumeDownloads();

        AudioPlayer player(&logger);
        player.setVolume(config.volume);

        // Что загружено сейчас: абсолютный путь трека — ключ и для сохранённого
        // сдвига текста, и для настройки session.track. В демо-режиме трека нет.
        std::string currentTrack;
        // Аудио текущего трека: по нему ищется текст и видно, что рядом появился
        // или изменился LRC. У внешнего трека и в демо-режиме файла нет.
        fs::path loadedAudio;
        std::string offsetKey;
        fs::path lyricsPath;
        bool lyricsExist = false;
        // Текст изменяемый: редактор таймкодов правит метки на месте.
        slmm::Lyrics lyrics;

        auto applyTrackView = [&](int index) {
            const bool valid = index >= 0 && index < queue.size();
            const slmm::QueueItem* item = valid ? &queue.items()[static_cast<std::size_t>(index)] : nullptr;
            state.track.title = item ? itemTitle(*item) : std::string();
            state.track.artist = item ? itemArtist(*item) : std::string();
            state.track.badge = item ? std::string(slmm::queueBadge(item->source)) : std::string();
            state.track.status = item ? slmm::queueStatusText(*item) : std::string();
            state.track.source = item ? item->source : slmm::SourceKind::Local;
            state.track.index = valid ? index : -1;
            state.track.count = queue.size();
            // Курсор очереди стоит на играющем треке: после переключения и при
            // запуске список показывает то же место, что и транспорт.
            state.cursor = valid ? index : -1;
        };

        auto loadLyricsFor = [&](const fs::path& audio) {
            std::string lyricsText;
            lyricsPath = lyricsForTrack(audio, configuredLyrics, defaultSynced);
            lyricsExist = !lyricsPath.empty() && slmm::readFile(lyricsPath, lyricsText);
            lyrics = slmm::parseLyrics(lyricsText);
            if (!lyricsPath.empty() && !lyricsExist) {
                logger.warning("файл текста не найден: " + utf8FromPath(lyricsPath));
            }
            logger.info("текст: строк " + std::to_string(lyrics.lines.size()) + ", файл " +
                        (lyricsPath.empty() ? std::string("не найден") : utf8FromPath(lyricsPath)) +
                        (lyrics.hasOffset ? ", offset " + std::to_string(lyrics.offset) : std::string()));
        };

        // Отпечаток файлов текста текущего трека: время каталога ловит появление
        // и удаление LRC, время самого файла — правку меток. Явно заданный текст
        // (--lyrics или настройка lyrics) не перечитывается: он не часть живой
        // папки, и подменять его на лету нельзя.
        auto lyricsSignature = [&]() -> std::uint64_t {
            if (loadedAudio.empty() || !configuredLyrics.empty()) return 0;
            std::uint64_t stamp = 1469598103934665603ull;
            auto mix = [&stamp](const fs::path& path) {
                std::error_code code;
                const auto time = fs::last_write_time(path, code);
                if (code) return;
                stamp = (stamp ^ static_cast<std::uint64_t>(time.time_since_epoch().count())) * 1099511628211ull;
                const auto size = fs::file_size(path, code);
                stamp = (stamp ^ (code ? 0ull : static_cast<std::uint64_t>(size))) * 1099511628211ull;
            };
            mix(defaultSynced);
            // Каталог трека сторож нужен только когда трек лежит вне папки
            // музыки: у самой папки свой сторож по составу, и лишний пересбор
            // текста там ни к чему.
            if (loadedAudio.parent_path() != musicDir) mix(loadedAudio.parent_path());
            for (const wchar_t* extension : {L".lrc", L".txt"}) {
                fs::path candidate = defaultSynced / loadedAudio.filename();
                candidate.replace_extension(extension);
                mix(candidate);
            }
            fs::path beside = loadedAudio;
            beside.replace_extension(L".lrc");
            mix(beside);
            return stamp;
        };

        // Открытие трека вместе с его текстом и сдвигом: один код нужен и при
        // запуске, и при переключении клавишами N/P.
        auto loadTrack = [&](int index, bool resumeSavedPosition) -> bool {
            if (index < 0 || index >= queue.size()) return false;
            slmm::QueueItem& item = queue.items()[static_cast<std::size_t>(index)];
            if (slmm::isExternalItem(item)) {
                // Внешний трек играется из кэша: MCI с диском работает так же,
                // как с локальным файлом, поэтому перемотка, пауза и повтор
                // остаются прежними. Пока файла нет — просим загрузку, звук
                // появится сам по событию Download.
                player.close();
                currentTrack = item.id;
                loadedAudio.clear();
                offsetKey.clear();
                state.lyricsOffset = 0;
                applyTrackView(index);

                // Текст внешнего трека лежит в кэше LRCLIB: рядом с аудио его нет.
                const slmm::SourceTrack track = itemAsTrack(item);
                const slmm::source::LrcLibQuery query{track.artist, track.title, std::string(), track.durationMs};
                lyricsPath = lyricsCacheDir / slmm::source::lrcLibCacheFileName(query);
                std::string text;
                lyricsExist = slmm::fileExists(lyricsPath) && slmm::readFile(lyricsPath, text);
                lyrics = lyricsExist ? slmm::parseLyrics(text) : slmm::Lyrics{};

                const fs::path cached = pathFromUtf8(item.path);
                if (slmm::queueItemPlayable(item) && slmm::fileExists(cached)) {
                    slmm::AudioError openError;
                    if (!player.open(cached, &openError)) {
                        state.notice = openError.text;
                        logger.warning("скачанный трек не открылся: " + utf8FromPath(cached));
                        return false;
                    }
                    // Сдвиг внешнего трека привязан к источнику и id, а не к пути
                    // в кэше: кэш можно очистить, а настройка должна остаться.
                    offsetKey = itemKey(item);
                    if (const auto stored = config.lyricsOffsets.find(offsetKey);
                        stored != config.lyricsOffsets.end()) {
                        state.lyricsOffset = stored->second;
                    }
                    state.notice = std::string(slmm::queueBadge(item.source)) + " " + itemTitle(item);
                    return true;
                }

                if (!item.path.empty() && !slmm::fileExists(cached)) item.path.clear();
                queueDownload(index, true);
                const std::string stateText = slmm::queueStatusText(item);
                state.notice = std::string(slmm::queueBadge(item.source)) + " " +
                               (stateText.empty() ? std::string("not downloaded yet") : stateText);
                return true;
            }
            const std::string& path = item.id;
            const fs::path audio = pathFromUtf8(path);
            player.close();

            slmm::AudioError openError;
            if (!player.open(audio, &openError)) {
                state.notice = openError.text;
                return false;
            }

            currentTrack = path;
            loadedAudio = audio;
            applyTrackView(index);

            // Сдвиг текста хранится по пути трека, поэтому у каждой записи он свой.
            offsetKey = lyricsOffsetKey(config.lyricsOffsets, currentTrack);
            state.lyricsOffset = 0;
            const auto storedOffset = config.lyricsOffsets.find(offsetKey);
            if (storedOffset != config.lyricsOffsets.end()) {
                state.lyricsOffset = storedOffset->second;
                logger.info("сдвиг текста из настроек: " + slmm::formatLyricOffset(state.lyricsOffset));
            }

            loadLyricsFor(audio);

            // Позиция продолжается только для того же файла: чужой трек начинается с нуля.
            const bool sameTrack = resumeSavedPosition && slmm::samePath(config.track, currentTrack);
            const int startPosition = sameTrack && !options.fresh && config.resume
                                          ? slmm::resumePosition(config.position, player.duration())
                                          : 0;
            if (startPosition > 0) {
                player.seek(startPosition);
                state.notice = "Resumed at " + formatTime(startPosition);
                logger.info("продолжение с " + formatTime(startPosition));
            } else if (resumeSavedPosition && options.fresh) {
                state.notice = "Started from the beginning";
            }
            return true;
        };

        // Переход к другому треку. Редактор таймкодов относится к прежней записи,
        // поэтому при смене трека он закрывается и несохранённые метки теряются.
        auto switchTrack = [&](int index) {
            const bool droppedEdits = state.editMode || state.lyricsDirty;
            state.editMode = false;
            state.editIndex = 0;
            state.lyricsDirty = false;
            state.saveLyricsRequested = false;

            if (!loadTrack(index, false)) return;
            queue.select(index);
            const std::string stateText = slmm::queueStatusText(queue.items()[static_cast<std::size_t>(index)]);
            state.notice = "Track " + std::to_string(index + 1) + "/" + std::to_string(queue.size()) + ": " +
                           slmm::toUpperAscii(state.track.title) +
                           (stateText.empty() ? std::string() : "  (" + stateText + ")") +
                           (droppedEdits ? std::string("  (timing edits dropped)") : std::string());
            logger.info("выбран трек: " + queue.items()[static_cast<std::size_t>(index)].id);
        };

        if (options.demo) {
            player.startDemo(kDemoDurationMs);
            applyTrackView(-1);
            // Демо проверяет интерфейс, поэтому текст берётся у первого трека папки:
            // без него правая панель оставалась бы пустой.
            loadedAudio = tracks.empty() ? fs::path{} : pathFromUtf8(tracks[0]);
            loadLyricsFor(loadedAudio);
            logger.info("запущен демо-режим");
        } else if (!loadTrack(trackIndex, true)) {
            std::cerr << "Ошибка: " << state.notice << '\n'
                      << "Проверьте файл или запустите slmm.exe --demo.\n";
            return 1;
        }

        // Живые папки: время последней проверки и подпись файлов текста. Подпись
        // снимается сразу после открытия трека — иначе первый же кадр посчитал
        // бы текст новым и перечитал его.
        Clock::time_point lastWatch = Clock::now();
        std::uint64_t lastLyricsSig = lyricsSignature();

        AsciiArt art;
        std::string artText;
        if (slmm::readFile(artPath, artText)) {
            if (!art.loadFromText(artText)) logger.warning("ASCII-арт пуст: " + artPath.string());
        } else {
            logger.warning("ASCII-арт не найден: " + artPath.string());
        }

        // Файл пишется не каждый кадр, а по изменению и раз в 20 секунд: так позиция
        // переживает и падение программы, и закрытие окна терминала.
        Config saved = config;
        Clock::time_point lastSave = Clock::now();
        auto saveNow = [&](bool quiet) {
            if (!saveEnabled) return;

            Config next = saved;
            next.volume = player.volume();
            if (!options.demo && !currentTrack.empty()) {
                next.track = currentTrack;
                next.position = player.isOpen() ? slmm::resumePosition(player.position(), player.duration()) : 0;
            }
            // Очередь — источник правды: выбранный пункт и состояния загрузки
            // должны пережить перезапуск. Источники и сеть сохраняются как есть:
            // экран настроек меняет config, а не отдельную копию.
            if (state.track.index >= 0) queue.select(state.track.index);
            next.queue = queue;
            next.soundcloud = config.soundcloud;
            next.lrclib = config.lrclib;
            next.net = config.net;
            // Настройка текста: режим и окно строк общие, сдвиг — свой у каждого трека.
            next.lyricsLines = state.visibleLines;
            next.lyricsMode = slmm::lyricsModeName(state.lyricsMode);
            if (!offsetKey.empty()) {
                if (state.lyricsOffset != 0) next.lyricsOffsets[offsetKey] = state.lyricsOffset;
                else next.lyricsOffsets.erase(offsetKey);
            }
            // Оформление сохраняется тем же путём, что и остальное: тема, цвета,
            // полосы, компоновка, масштаб обложки и центрирование.
            next.theme = slmm::themeName(state.theme);
            next.layoutMode = slmm::layoutModeName(state.layoutMode);
            next.barStyle = slmm::barStyleName(state.barStyle);
            next.artScale = slmm::clampArtScale(state.artScale);
            next.artSpeed = slmm::clampArtSpeed(state.artSpeed);
            next.center = state.center;
            // Сравнение по сериализованному виду не надо расширять при каждом
            // новом поле: очередь, источники и настройки сети уже внутри.
            if (slmm::writeConfig(next) == slmm::writeConfig(saved)) return;

            if (!slmm::ensureDirectory(configPath.parent_path())) {
                logger.warning("папка настроек не создаётся: " + utf8FromPath(configPath.parent_path()));
                saveEnabled = false;
                return;
            }
            std::string writeError;
            if (!slmm::writeFileAtomic(configPath, slmm::writeConfig(next), &writeError)) {
                logger.warning("настройки не записаны: " + writeError);
                saveEnabled = false;  // не повторять попытку каждые 20 секунд
                return;
            }
            saved = next;
            if (!quiet) {
                logger.info("состояние сохранено: громкость " + std::to_string(next.volume) + ", позиция " +
                            formatTime(next.position));
            }
        };

        // ------------------------------------------------------------------
        // S8: поиск, добавление и настройки источников
        // ------------------------------------------------------------------

        auto currentItem = [&]() -> const slmm::QueueItem* {
            const int index = state.track.index;
            if (index < 0 || index >= queue.size()) return nullptr;
            return &queue.items()[static_cast<std::size_t>(index)];
        };

        auto makeHit = [](const slmm::SourceTrack& track) {
            slmm::SearchHit hit;
            hit.track = track;
            hit.badge = std::string(slmm::queueBadge(track.kind));
            if (track.preview) hit.status = "30 s preview";
            else if (track.durationMs > 0) hit.status = slmm::formatClock(track.durationMs);
            return hit;
        };

        auto localHitsFor = [&](const std::string& query) {
            std::vector<slmm::SearchHit> hits;
            for (const slmm::QueueItem& item : queue.items()) {
                if (!slmm::isLocalItem(item)) continue;
                const std::string title = itemTitle(item);
                const std::string artist = itemArtist(item);
                if (!query.empty() && !containsFold(title, query) && !containsFold(artist, query) &&
                    !containsFold(item.id, query)) {
                    continue;
                }
                slmm::SourceTrack track = itemAsTrack(item);
                slmm::SearchHit hit = makeHit(track);
                hit.status = itemHasLyrics(item) ? "file  LRC" : "file";
                hits.push_back(std::move(hit));
            }
            return hits;
        };

        auto submitSearch = [&]() {
            const std::string query = trimCopy(state.input);
            activeSearchQuery = query;
            activeSearchFilter = state.sourceFilter;
            state.searchError.clear();
            state.searchCursor = 0;
            localSearchHits.clear();
            if (state.sourceFilter != slmm::SourceKind::SoundCloud) localSearchHits = localHitsFor(query);
            state.searchHits = localSearchHits;

            if (state.sourceFilter == slmm::SourceKind::Local) {
                state.searchBusy = false;
                state.notice = localSearchHits.empty() ? "No local tracks match" : "Local files";
                return;
            }
            if (query.empty()) {
                state.searchBusy = false;
                state.notice = "Type a query to search SoundCloud";
                return;
            }
            slmm::SourceRequest request;
            request.kind = slmm::SourceRequest::Kind::Search;
            request.serial = searchSerial = ++requestSerial;
            request.source = slmm::SourceKind::SoundCloud;
            request.text = query;
            state.searchBusy = true;
            worker->submit(request);
        };

        auto addLocalPreview = [&](const std::string& raw) -> bool {
            fs::path path = pathFromUtf8(raw);
            if (path.is_relative()) path = base / path;
            if (!slmm::fileExists(path)) {
                state.addError = "File not found: " + utf8FromPath(path);
                return false;
            }
            slmm::SourceTrack track;
            track.kind = slmm::SourceKind::Local;
            track.id = absoluteUtf8(path);
            const slmm::TrackInfo info = slmm::trackInfoFromPath(track.id);
            track.title = info.title;
            track.artist = info.artist;
            state.addPreview = {track};
            state.addPreviewReady = true;
            state.addPreviewQuery = state.input;
            state.addError.clear();
            state.notice = "ENTER adds the file to the queue";
            return true;
        };

        auto submitAdd = [&]() {
            const std::string text = trimCopy(state.input);
            activeAddQuery = text;
            state.addError.clear();
            state.addPreviewReady = false;
            state.addPreview.clear();
            if (text.empty()) {
                state.addError = "Paste a link or type a query";
                return;
            }

            const slmm::SourceLink link = slmm::parseSourceLink(text);
            if (link.kind == slmm::SourceKind::Local) {
                addLocalPreview(link.id.empty() ? text : link.id);
                return;
            }
            if (link.kind == slmm::SourceKind::SoundCloud) {
                slmm::SourceRequest request;
                request.kind = slmm::SourceRequest::Kind::Resolve;
                request.serial = addSerial = ++requestSerial;
                request.text = text;
                state.addBusy = true;
                worker->submit(request);
                return;
            }
            if (link.kind == slmm::SourceKind::Deezer || link.kind == slmm::SourceKind::Spotify) {
                state.addError = std::string(slmm::sourceKindName(link.kind)) + " is not connected yet";
                return;
            }

            // Не ссылка: ищем по очереди или на SoundCloud.
            if (state.sourceFilter == slmm::SourceKind::Local) {
                const std::vector<slmm::SearchHit> hits = localHitsFor(text);
                if (hits.empty()) {
                    state.addError = "No local tracks match";
                    return;
                }
                state.addPreview.clear();
                for (const slmm::SearchHit& hit : hits) state.addPreview.push_back(hit.track);
                state.addPreviewReady = true;
                state.addPreviewQuery = state.input;
                state.notice = "ENTER adds the found tracks";
                return;
            }

            slmm::SourceRequest request;
            request.kind = slmm::SourceRequest::Kind::Search;
            request.serial = addSerial = ++requestSerial;
            request.source = slmm::SourceKind::SoundCloud;
            request.text = text;
            state.addBusy = true;
            worker->submit(request);
        };

        auto addTracks = [&](const std::vector<slmm::SourceTrack>& tracks) {
            int added = 0;
            for (const slmm::SourceTrack& track : tracks) {
                if (track.kind == slmm::SourceKind::Unknown || track.id.empty()) continue;
                const slmm::QueueItem candidate = queueItemFromSource(track, track.preview);
                bool duplicate = false;
                for (const slmm::QueueItem& existing : queue.items()) {
                    if (existing.source == candidate.source && existing.id == candidate.id) {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate) continue;
                queue.add(candidate);
                lrcKnown[itemKey(candidate)] = false;
                // Новый внешний трек сразу уходит в загрузку: очередь — это и
                // есть список того, что должно оказаться в кэше.
                queueDownload(queue.size() - 1, true);
                ++added;
            }
            if (added <= 0) {
                state.notice = "Nothing new to add";
                return;
            }
            refreshPlaylist();
            state.screen = slmm::Screen::Player;
            state.input.clear();
            state.addPreviewReady = false;
            state.addPreview.clear();
            saveNow(true);
            state.notice = "Added " + std::to_string(added) + (added == 1 ? " track" : " tracks") + " to the queue";
        };

        auto submitLyrics = [&](int index) {
            if (index < 0 || index >= queue.size()) return;
            const slmm::QueueItem& item = queue.items()[static_cast<std::size_t>(index)];
            slmm::SourceRequest request;
            request.kind = slmm::SourceRequest::Kind::Lyrics;
            request.serial = lyricsSerial = ++requestSerial;
            request.track = itemAsTrack(item);
            request.force = true;
            if (slmm::isLocalItem(item)) request.audioPath = pathFromUtf8(item.id);
            lyricsJobs[request.serial] = index;
            worker->submit(request);
            state.notice = "Looking for lyrics...";
        };

        auto applySources = [&]() {
            state.sourcesApply = false;
            config.soundcloud.enabled = state.sources.soundcloudEnabled;
            config.soundcloud.clientId = trimCopy(state.sources.soundcloudClientId);
            config.lrclib.enabled = state.sources.lrclibEnabled;
            config.net.proxy = trimCopy(state.sources.proxy);
            config.net.cacheLimitMb = std::max(0, state.sources.cacheLimitMb);
            resetWorker();
            saveNow(true);
            lrcKnown.clear();
            refreshPlaylist();
            state.notice = "Sources updated";
        };

        Clock::time_point cacheClearArmed{};
        auto requestClearCache = [&]() {
            const auto now = Clock::now();
            if (now >= cacheClearArmed) {
                cacheClearArmed = now + std::chrono::seconds(5);
                state.notice = "Press W or ENTER again within 5 s to clear the cache";
                return;
            }
            cacheClearArmed = Clock::time_point{};
            if (cacheRoot.empty()) {
                state.notice = "Cache path is empty";
                return;
            }
            // Текущий внешний трек играется из кэша, а удалить открытый файл
            // Windows не даст: сначала закрываем MCI.
            if (state.track.index >= 0 && state.track.index < queue.size() &&
                slmm::isExternalItem(queue.items()[static_cast<std::size_t>(state.track.index)])) {
                player.close();
            }
            std::error_code removeError;
            fs::remove_all(cacheRoot, removeError);
            if (removeError) {
                state.notice = "Cache not cleared: " + removeError.message();
                return;
            }
            // Пути в очереди указывали в удалённую папку: пункт снова ждёт
            // загрузки, иначе следующий Enter искал бы несуществующий файл.
            for (slmm::QueueItem& item : queue.items()) {
                if (!slmm::isExternalItem(item)) continue;
                item.path.clear();
                item.progress = 0;
                item.error.clear();
                if (item.source == slmm::SourceKind::Spotify) item.state = slmm::DownloadState::MetadataOnly;
                else if (item.state != slmm::DownloadState::Unavailable) item.state = slmm::DownloadState::Queued;
            }
            lrcKnown.clear();
            refreshPlaylist();
            state.notice = "Cache cleared";
            logger.info("кэш очищен: " + utf8FromPath(cacheRoot));
        };

        auto openCurrentService = [&]() {
            const slmm::QueueItem* item = currentItem();
            if (!item) {
                state.notice = "No track selected";
                return;
            }
            if (slmm::isLocalItem(*item)) {
                state.notice = "This track has no service page";
                return;
            }
            const slmm::SourceKind choice = state.serviceChoice;
            if (item->source != choice) {
                state.notice = std::string("This track is not from ") + std::string(slmm::sourceKindName(choice));
                return;
            }
            std::string url = item->sourceUrl;
            if (url.empty()) {
                if (choice == slmm::SourceKind::SoundCloud) url = item->id;
                else if (choice == slmm::SourceKind::Deezer) {
                    url = "https://www.deezer.com/track/" + item->id;
                } else if (choice == slmm::SourceKind::Spotify) {
                    url = "spotify:track:" + item->id;
                }
            }
            if (url.empty()) {
                state.notice = "This track has no service page";
                return;
            }
            const std::string error = openInShell(url);
            state.notice = error.empty() ? "Opened in " + std::string(slmm::sourceKindName(choice)) : error;
        };

        Terminal terminal;
        Canvas canvas;
        RenderCache cache;
        // RGB-темы выводятся только в терминале с VT, иначе цвет берётся из
        // палитры консоли.
        canvas.setVt(terminal.vt());

        // Палитра собирается из темы и пользовательских цветов настроек. Смена
        // темы клавишей перекрашивает кадр, не требуя перезапуска.
        auto paletteFor = [&config](int theme) {
            slmm::Palette palette = slmm::makePalette(theme);
            for (const auto& entry : config.themeColors) {
                slmm::applyColorOverride(palette, entry.first, entry.second);
            }
            return palette;
        };
        int appliedTheme = -1;

        Clock::time_point lastFrame = Clock::now();
        bool trackEnded = false;
        while (state.running) {
            slmm::handleKey(player, state, lyrics, cache);

            // Ответы фонового потока. Номер запроса отсекает устаревший поиск:
            // пока приходит старый ответ, пользователь уже мог набрать новый.
            slmm::SourceEvent event;
            while (worker->poll(event)) {
                switch (event.kind) {
                    case slmm::SourceRequest::Kind::Resolve: {
                        if (event.serial != addSerial) break;
                        state.addBusy = false;
                        if (!event.ok) {
                            state.addError = event.error.empty() ? "Could not resolve the link" : event.error;
                            break;
                        }
                        state.addPreview = std::move(event.tracks);
                        state.addPreviewReady = !state.addPreview.empty();
                        state.addPreviewQuery = state.input;
                        state.addError = state.addPreviewReady ? std::string() : "Nothing found at this link";
                        break;
                    }
                    case slmm::SourceRequest::Kind::Search: {
                        if (event.serial == addSerial) {
                            state.addBusy = false;
                            if (trimCopy(state.input) != activeAddQuery) break;
                            if (!event.ok) {
                                state.addError = event.error.empty() ? "Search failed" : event.error;
                                break;
                            }
                            if (event.tracks.empty()) {
                                state.addError = "Nothing found";
                                break;
                            }
                            // В Add запрос — это выбор одного трека; список целиком
                            // удобнее смотреть и добавлять на экране Search.
                            state.addPreview = {event.tracks.front()};
                            state.addPreviewReady = true;
                            state.addPreviewQuery = state.input;
                            state.addError.clear();
                            break;
                        }
                        if (event.serial != searchSerial) break;
                        state.searchBusy = false;
                        if (activeSearchQuery != trimCopy(state.input) || activeSearchFilter != state.sourceFilter) {
                            break;
                        }
                        if (!event.ok) {
                            state.searchError = event.error.empty() ? "Search failed" : event.error;
                            break;
                        }
                        state.searchHits = localSearchHits;
                        for (const slmm::SourceTrack& track : event.tracks) {
                            state.searchHits.push_back(makeHit(track));
                        }
                        if (state.searchHits.empty()) state.searchError = "No results";
                        break;
                    }
                    case slmm::SourceRequest::Kind::Lyrics: {
                        const auto job = lyricsJobs.find(event.serial);
                        if (job == lyricsJobs.end()) break;
                        const int index = job->second;
                        lyricsJobs.erase(job);
                        if (index < 0 || index >= queue.size()) break;
                        const slmm::QueueItem& item = queue.items()[static_cast<std::size_t>(index)];
                        const std::string key = itemKey(item);
                        if (!event.ok) {
                            lrcKnown[key] = false;
                            if (index == state.track.index) {
                                state.notice = "Lyrics: " + (event.error.empty() ? "not found" : event.error);
                            }
                            break;
                        }
                        lrcKnown[key] = true;
                        if (index == state.track.index) {
                            if (slmm::isLocalItem(item)) {
                                loadLyricsFor(pathFromUtf8(item.id));
                            } else {
                                std::string text;
                                if (slmm::readFile(event.path, text)) {
                                    lyricsPath = event.path;
                                    lyricsExist = true;
                                    lyrics = slmm::parseLyrics(text);
                                }
                            }
                            state.notice = "Lyrics found";
                        }
                        refreshPlaylist();
                        break;
                    }
                    case slmm::SourceRequest::Kind::Download: {
                        const auto job = downloadKeys.find(event.serial);
                        if (job == downloadKeys.end()) break;  // задание отменено (сброс работника)
                        const std::string key = job->second;
                        const int index = indexByKey(key);
                        if (index < 0) {  // пункт убрали из очереди во время загрузки
                            downloadKeys.erase(job);
                            downloadSerials.erase(key);
                            break;
                        }
                        slmm::QueueItem& item = queue.items()[static_cast<std::size_t>(index)];

                        if (!event.finished) {
                            item.state = slmm::DownloadState::Downloading;
                            item.progress = std::clamp(event.progress, 0, 99);
                            refreshPlaylist();
                            if (index == state.track.index) applyTrackView(index);
                            break;
                        }

                        downloadKeys.erase(job);
                        downloadSerials.erase(key);
                        if (!event.ok) {
                            item.progress = 0;
                            item.state = event.state == slmm::DownloadState::Unavailable
                                             ? slmm::DownloadState::Unavailable
                                             : slmm::DownloadState::Error;
                            item.error = event.error;
                            state.notice =
                                "Download failed: " + (event.error.empty() ? itemTitle(item) : event.error);
                            logger.warning("загрузка не удалась: " + itemTitle(item) + " — " + event.error);
                        } else {
                            item.path = utf8FromPath(event.path);
                            item.progress = 100;
                            item.error.clear();
                            item.state = event.state == slmm::DownloadState::Preview
                                             ? slmm::DownloadState::Preview
                                             : slmm::DownloadState::Ready;
                            logger.info("скачано: " + itemTitle(item) + " -> " + item.path);
                            if (index == state.track.index) {
                                // Файл появился: открываем его сразу, без второго Enter.
                                loadTrack(index, false);
                            } else {
                                state.notice = "Downloaded: " + itemTitle(item);
                            }
                        }
                        refreshPlaylist();
                        if (index == state.track.index && event.ok) applyTrackView(index);
                        saveNow(true);
                        break;
                    }
                    case slmm::SourceRequest::Kind::NetCheck: {
                        if (event.serial != netSerial) break;
                        state.sourcesReport = event.report.empty() ? event.error : event.report;
                        state.notice = event.ok ? "Network check finished" : "Network check failed: " + event.error;
                        break;
                    }
                }
            }

            // Просьбы экранов. Сеть и файлы выполняются здесь, после кадра ввода.
            if (state.searchSubmit) {
                state.searchSubmit = false;
                submitSearch();
            }
            if (state.addSubmit) {
                state.addSubmit = false;
                submitAdd();
            }
            if (state.addConfirm) {
                state.addConfirm = false;
                addTracks(state.addPreview);
            }
            if (state.searchAdd >= 0) {
                const int index = state.searchAdd;
                state.searchAdd = -1;
                if (index >= 0 && index < static_cast<int>(state.searchHits.size())) {
                    addTracks({state.searchHits[static_cast<std::size_t>(index)].track});
                }
            }
            if (state.lyricsRequest >= 0) {
                const int index = state.lyricsRequest;
                state.lyricsRequest = -1;
                submitLyrics(index);
            }
            if (state.openServiceRequest) {
                state.openServiceRequest = false;
                openCurrentService();
            }
            if (state.clearCacheRequest) {
                state.clearCacheRequest = false;
                requestClearCache();
            }
            if (state.sourcesNeedsFill) {
                state.sourcesNeedsFill = false;
                state.sources.soundcloudEnabled = config.soundcloud.enabled;
                state.sources.soundcloudClientId = config.soundcloud.clientId;
                state.sources.lrclibEnabled = config.lrclib.enabled;
                state.sources.proxy = config.net.proxy;
                state.sources.cacheLimitMb = config.net.cacheLimitMb;
                state.sources.row = 0;
                state.sources.editing = false;
                state.sources.buffer.clear();
            }
            if (state.sourcesApply) applySources();
            if (state.sourcesAction != slmm::SourcesAction::None) {
                const slmm::SourcesAction action = state.sourcesAction;
                state.sourcesAction = slmm::SourcesAction::None;
                if (action == slmm::SourcesAction::WarpPreset) {
                    state.sources.proxy = "http://127.0.0.1:40000";
                    applySources();
                    state.notice = "Proxy set to the WARP preset";
                } else if (action == slmm::SourcesAction::ClearCache) {
                    requestClearCache();
                } else if (action == slmm::SourcesAction::NetCheck) {
                    slmm::SourceRequest request;
                    request.kind = slmm::SourceRequest::Kind::NetCheck;
                    request.serial = netSerial = ++requestSerial;
                    state.notice = "Checking the network...";
                    worker->submit(request);
                }
            }

            if (appliedTheme != state.theme) {
                appliedTheme = state.theme;
                canvas.setPalette(paletteFor(state.theme));
            }

            // Выбор в очереди: клик, Enter или стрелка с Enter. Тот же трек —
            // перезапуск с начала, другой — открытие через switchTrack.
            if (state.playRequest >= 0) {
                const int requested = state.playRequest;
                state.playRequest = -1;
                if (options.demo) {
                    state.notice = "Demo mode has no track list";
                } else if (requested >= 0 && requested < queue.size()) {
                    const slmm::QueueItem& item = queue.items()[static_cast<std::size_t>(requested)];
                    const bool cached = slmm::queueItemPlayable(item) && slmm::fileExists(pathFromUtf8(item.path));
                    if (requested == state.track.index && slmm::isLocalItem(item)) {
                        player.seek(0);
                        state.notice = "Track restarted from the beginning";
                    } else if (requested == state.track.index) {
                        // Тот же внешний трек: файл в кэше — открываем/продолжаем,
                        // нет файла (ошибка, очистка кэша) — качаем заново.
                        if (cached && player.isOpen()) state.notice = "Playing from the cache";
                        else if (cached) loadTrack(requested, false);
                        else queueDownload(requested, false);
                    } else {
                        switchTrack(requested);
                    }
                }
            }

            // Переход по списку — до сохранения настроек и редактора: несохранённые
            // метки прежнего трека не должны записаться в файл нового.
            if (state.trackChange != 0) {
                const int delta = state.trackChange;
                state.trackChange = 0;
                if (options.demo) {
                    state.notice = "Demo mode has no track list";
                } else {
                    const int next = slmm::advanceIndex(state.track.index, queue.size(), delta);
                    if (next < 0) state.notice = queue.empty() ? "The queue is empty" : "No playable track";
                    else if (next == state.track.index) state.notice = "Only one track in the queue";
                    else switchTrack(next);
                }
            }

            // Изменение настройки текста пишется сразу: сдвиг не должен теряться
            // при падении терминала. Сама запись идёт только при реальном изменении.
            if (state.settingsDirty) {
                state.settingsDirty = false;
                saveNow(true);
            }

            // Редактор таймкодов просит запись файла; экран файлов не трогает.
            if (state.saveLyricsRequested) {
                state.saveLyricsRequested = false;
                // В демо-режиме currentTrack пуст, и файл пишется рядом с текстом.
                const fs::path target = lyricsSavePath(pathFromUtf8(currentTrack), lyricsPath);
                if (target.empty()) {
                    state.notice = "No file to save the lyrics to";
                } else {
                    // Смещение запекается в файл, чтобы сохранённый LRC был корректен и
                    // без настроек. Если настройки не пишутся (--no-save, битый или
                    // более новый config), смещение остаётся отдельным: иначе при
                    // следующем запуске оно легло бы на уже сдвинутые метки второй раз.
                    slmm::Lyrics output = lyrics;
                    const int bakedOffset = saveEnabled ? state.lyricsOffset : 0;
                    slmm::bakeLyricOffset(output.lines, bakedOffset);
                    std::string writeError;
                    if (slmm::writeFileAtomic(target, slmm::writeLyrics(output), &writeError)) {
                        lyricsPath = target;
                        state.lyricsDirty = false;
                        // Файл записан нами: отпечаток снимается сразу, иначе сторож
                        // принял бы свою же запись за чужую правку и перечитал текст.
                        lastLyricsSig = lyricsSignature();
                        if (bakedOffset != 0) {
                            lyrics = output;
                            state.lyricsOffset = 0;
                            state.settingsDirty = false;
                            // Запись настроек сразу: иначе при сбое между файлами LRC и
                            // config.json сдвиг применился бы к запечённым меткам снова.
                            saveNow(true);
                        }
                        state.notice = "Lyrics saved: " + utf8FromPath(target);
                        logger.info("таймкоды сохранены: " + utf8FromPath(target));
                    } else {
                        state.notice = "Lyrics not saved: " + writeError;
                        logger.warning("таймкоды не сохранены: " + writeError);
                    }
                }
            }

            const auto now = Clock::now();
            const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastFrame).count();
            if (gap > kResumeGapMs) {
                // Возврат из сна: часы прыгнули, поэтому позиция пересинхронизируется.
                logger.info("возврат из сна (" + std::to_string(gap) + " мс), кадр перерисован");
                player.onResume();
                canvas.invalidate();
            }
            lastFrame = now;

            // ------------------------------------------------------------------
            // Живые папки: music и synced читаются заново без перезапуска
            // ------------------------------------------------------------------
            if (now - lastWatch >= std::chrono::milliseconds(kWatchIntervalMs)) {
                lastWatch = now;

                // Новый файл в папке музыки дописывается в очередь сразу, как при
                // запуске: список треков и плашки [LRC] обновляются в том же кадре.
                if (musicIsFolder) {
                    const slmm::TrackList found = scanMusic(musicDir, logger, true);
                    if (found != tracks) {
                        tracks = found;
                        const int added = addFolderTracks(tracks);
                        if (added > 0) {
                            lrcKnown.clear();
                            refreshPlaylist();
                            saveNow(true);
                            state.notice = "Added " + std::to_string(added) +
                                           (added == 1 ? " track from the music folder"
                                                       : " tracks from the music folder");
                            logger.info("живая папка: добавлено треков " + std::to_string(added));
                        }
                    }
                }

                // Текст текущего трека: появление, правка и удаление LRC видны по
                // времени файлов. Позиция воспроизведения не трогается, поэтому
                // подсветка сразу встаёт на строку текущего места, даже если трек
                // давно играет с середины.
                const std::uint64_t signature = lyricsSignature();
                if (signature != lastLyricsSig) {
                    // Незаписанные метки редактора важнее файла на диске: текст
                    // перечитается, когда редактор закроется.
                    if (!state.editMode && !state.lyricsDirty) {
                        lastLyricsSig = signature;
                        const fs::path previous = lyricsPath;
                        loadLyricsFor(loadedAudio);
                        lrcKnown.clear();
                        refreshPlaylist();
                        if (previous != lyricsPath) {
                            state.notice = lyricsExist ? "Lyrics found and synced" : "Lyrics file removed";
                        } else {
                            state.notice = "Lyrics reloaded";
                        }
                    }
                }
            }

            if (saveEnabled && now - lastSave >= std::chrono::seconds(kSaveIntervalSec)) {
                lastSave = now;
                saveNow(true);
            }

            // Фейды и отложенная пауза двигаются раз в кадр.
            player.tick();

            // Конец трека: очередь играет дальше сама. Переход только на смене
            // состояния, иначе следующий кадр открывал бы трек заново. Повтор и
            // пауза в конце — штучные, и в демо-режиме списка дорожек нет.
            const bool ended = player.mode() == slmm::PlaybackMode::Finished;
            if (ended && !trackEnded && !player.paused() && !player.loop() && !options.demo &&
                queue.size() > 1) {
                const int next = slmm::advanceIndex(state.track.index, queue.size(), 1);
                if (next >= 0) switchTrack(next);
            }
            trackEnded = ended;

            const auto [width, height] = terminal.size();
            canvas.begin(width, height);
            slmm::render(canvas, player, art, lyrics.lines, lyricsExist, cache, state,
                         terminal.uptime().count());
            canvas.present();
            Sleep(kFrameDelayMs);
        }

        saveNow(false);
        player.close();
        logger.info("выход");
    } catch (const std::exception& failure) {
        logger.error(std::string("исключение: ") + failure.what());
        std::cerr << "Ошибка: " << failure.what() << '\n';
        return 1;
    }
    return 0;
}
