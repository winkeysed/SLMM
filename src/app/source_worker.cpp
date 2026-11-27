#include "app/source_worker.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "app/net_check.h"
#include "core/cache.h"
#include "core/log.h"
#include "net/http_client.h"
#include "platform/net_transport.h"
#include "source/lrclib_source.h"
#include "source/soundcloud_resolver.h"
#include "source/soundcloud_source.h"

namespace slmm {
namespace {

net::HttpSettings settingsFor(const NetConfig& net) {
    net::HttpSettings settings;
    settings.connectTimeoutMs = net.connectTimeoutMs;
    settings.receiveTimeoutMs = net.receiveTimeoutMs;
    settings.requestBudgetMs = net.requestBudgetMs;
    settings.retries = net.retries;
    settings.userAgent = net.userAgent;
    return settings;
}

source::SoundCloudAuthConfig authFor(const SoundCloudConfig& config) {
    source::SoundCloudAuthConfig auth;
    auth.clientId = config.clientId;
    return auth;
}

// Spotify ещё не подключён. Ссылку не теряем: id и адрес годятся для будущего
// каталога и для кнопки «открыть в клиенте», но метаданных без API нет.
SourceTrack spotifyPlaceholder(const SourceLink& link) {
    SourceTrack track;
    track.kind = SourceKind::Spotify;
    track.id = link.id;
    track.title = link.id.empty() ? link.url : link.id;
    track.sourceUrl = link.url;
    return track;
}

}  // namespace

struct SourceWorker::Impl {
    NetConfig net;
    SoundCloudConfig soundcloud;
    LrcLibConfig lrclib;
    std::filesystem::path lyricsCacheDir;
    std::filesystem::path audioCacheDir;
    int cacheLimitMb = 0;

    std::thread thread;
    std::thread downloadThread;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<SourceRequest> jobs;
    std::deque<SourceRequest> downloads;
    std::deque<SourceEvent> events;
    bool stopping = false;

    Impl(NetConfig netConfig, SoundCloudConfig soundcloudConfig, LrcLibConfig lrcLibConfig,
         std::filesystem::path cacheDir, std::filesystem::path audioDir, int limitMb)
        : net(std::move(netConfig)),
          soundcloud(std::move(soundcloudConfig)),
          lrclib(std::move(lrcLibConfig)),
          lyricsCacheDir(std::move(cacheDir)),
          audioCacheDir(std::move(audioDir)),
          cacheLimitMb(std::max(0, limitMb)) {}

    void push(SourceEvent event) {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(std::move(event));
    }

    // Сеть за ключом и метаданными: поток интерфейса её не ждёт.
    void run() {
        using platform::DefaultTransport;

        // WinHTTP с запасным OpenSSL: если системный TLS сломан, сеть всё
        // равно работает, а SOCKS5 обслуживает OpenSSL.
        DefaultTransport transport;
        transport.setTimeouts(net.connectTimeoutMs, net.receiveTimeoutMs);
        transport.setUserAgent(net.userAgent);
        transport.setProxy(net.proxy);
        transport.setProxyBypass(net.proxyBypass);

        net::HttpClient http(transport, settingsFor(net));
        source::SoundCloudSource sc(http, authFor(soundcloud));
        sc.setEnabled(soundcloud.enabled);
        source::LrcLibSource lrc(http);
        lrc.setEnabled(lrclib.enabled);
        lrc.setCacheDir(lyricsCacheDir);

        // Публичный client_id из веб-версии: api-v2 принимает его параметром
        // client_id, OAuth-токен для публичного поиска и стриминга не нужен.
        // Заданный вручную ключ важнее и ходит тем же путём.
        source::SoundCloudResolver resolver(http);
        if (!soundcloud.clientId.empty()) resolver.setClientId(soundcloud.clientId);
        const auto ensureScClientId = [&sc, &resolver](std::string& error) {
            if (sc.usesPublicApi()) return true;
            if (!resolver.ensureClientId(error)) return false;
            sc.setPublicClientId(resolver.clientId());
            return true;
        };

        for (;;) {
            SourceRequest request;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [this]() { return stopping || !jobs.empty(); });
                if (stopping) return;
                request = std::move(jobs.front());
                jobs.pop_front();
            }

            SourceEvent event;
            event.kind = request.kind;
            event.serial = request.serial;
            try {
                switch (request.kind) {
                    case SourceRequest::Kind::Resolve: {
                        const SourceLink link = parseSourceLink(request.text);
                        if (link.kind == SourceKind::SoundCloud) {
                            if (!sc.enabled()) {
                                event.error = "SoundCloud is disabled in the sources settings";
                                break;
                            }
                            if (!ensureScClientId(event.error)) break;
                            event.ok = sc.resolve(link, event.tracks, event.error);
                        } else if (link.kind == SourceKind::Spotify) {
                            // Метаданные без API: только id и ссылка.
                            event.tracks.push_back(spotifyPlaceholder(link));
                            event.ok = true;
                        } else {
                            event.error = "This link is not a connected music service";
                        }
                        break;
                    }
                    case SourceRequest::Kind::Search: {
                        if (request.source != SourceKind::SoundCloud) {
                            event.error = "This source is not connected yet";
                            break;
                        }
                        if (!sc.enabled()) {
                            event.error = "SoundCloud is disabled in the sources settings";
                            break;
                        }
                        if (!ensureScClientId(event.error)) break;
                        SourceSearchOptions options;
                        options.limit = 25;
                        SourceSearchResult result;
                        event.ok = sc.search(request.text, options, result, event.error);
                        if (event.ok) event.tracks = std::move(result.tracks);
                        break;
                    }
                    case SourceRequest::Kind::Lyrics: {
                        if (!lrc.enabled()) {
                            event.error = "LRCLIB is disabled in the sources settings";
                            break;
                        }
                        if (request.force) lrc.forgetRequests();
                        source::LrcLibQuery query;
                        query.artist = request.track.artist;
                        query.track = request.track.title;
                        query.durationMs = request.track.durationMs;
                        event.ok = lrc.ensureLyrics(query, request.audioPath, event.path, event.error);
                        if (!event.ok && event.error.empty()) event.error = "No lyrics found";
                        break;
                    }
                    case SourceRequest::Kind::NetCheck: {
                        NetCheckResult result;
                        event.ok = runNetCheck(net, result, event.error);
                        if (event.ok) event.report = formatNetCheck(result);
                        break;
                    }
                    case SourceRequest::Kind::Download:
                        // Загрузки обслуживает отдельный поток.
                        continue;
                }
            } catch (const std::exception& failure) {
                event.ok = false;
                event.error = std::string("source worker: ") + failure.what();
            } catch (...) {
                event.ok = false;
                event.error = "source worker: unknown error";
            }
            push(std::move(event));
        }
    }

    // Сколько сейчас занимает аудиокэш и кого пора удалить. keep — только что
    // скачанный файл: он остаётся при любом лимите.
    void enforceCacheLimit(const std::filesystem::path& keep) {
        if (cacheLimitMb <= 0 || audioCacheDir.empty()) return;
        const std::uint64_t limit = static_cast<std::uint64_t>(cacheLimitMb) * 1024u * 1024u;

        std::vector<CacheEntry> entries;
        std::error_code code;
        for (std::filesystem::recursive_directory_iterator it(audioCacheDir, code), end; it != end;
             it.increment(code)) {
            if (code) break;
            if (!it->is_regular_file(code) || code) {
                code.clear();
                continue;
            }
            CacheEntry entry;
            entry.path = it->path();
            entry.size = static_cast<std::uint64_t>(it->file_size(code));
            if (code) {
                code.clear();
                entry.size = 0;
            }
            const auto stamp = it->last_write_time(code);
            if (!code) {
                entry.modifiedMs =
                    std::chrono::duration_cast<std::chrono::milliseconds>(stamp.time_since_epoch()).count();
            }
            code.clear();
            entries.push_back(std::move(entry));
        }

        for (const std::filesystem::path& victim : planCacheEviction(std::move(entries), limit, keep)) {
            std::error_code removeError;
            std::filesystem::remove(victim, removeError);
        }
    }

    bool isStopping() {
        std::lock_guard<std::mutex> lock(mutex);
        return stopping;
    }

    // Один трек: подписанный адрес потока, затем файл в кэш с прогрессом.
    void downloadOne(source::SoundCloudSource& sc, source::SoundCloudResolver& resolver,
                     const SourceRequest& request, SourceEvent& event) {
        event.finished = true;
        event.progress = 0;
        event.state = DownloadState::Error;

        const SourceTrack& track = request.track;
        if (track.kind != SourceKind::SoundCloud) {
            event.error = "Downloading is only supported for SoundCloud";
            return;
        }
        if (track.id.empty() || request.downloadDir.empty()) {
            event.error = "Nothing to download";
            return;
        }
        if (!sc.enabled()) {
            event.error = "SoundCloud is disabled in the sources settings";
            return;
        }
        if (!sc.usesPublicApi()) {
            if (!resolver.ensureClientId(event.error)) return;
            sc.setPublicClientId(resolver.clientId());
        }

        std::string url;
        std::string mime;
        std::string error;
        DownloadState state = DownloadState::Ready;

        // Основной путь — веб-версия: ссылка страницы -> media.transcodings ->
        // подписанный поток. Он же сам обновляет client_id на 401/403.
        if (!track.preview && !track.sourceUrl.empty()) {
            source::ScStreamResult stream;
            if (resolver.resolveStreamUrl(track.sourceUrl, stream)) {
                url = stream.url;
                mime = stream.mimeType;
            } else if (!stream.error.empty()) {
                error = stream.error;
            }
        }

        // Запасной путь — api-v2: он же единственный для 30-секундного превью,
        // у которого нет отдельного стрима, кроме preview_url.
        if (url.empty()) {
            if (!sc.streamUrl(track, url, state, error)) {
                event.error = error.empty() ? "SoundCloud did not return an audio stream" : error;
                return;
            }
        }
        if (url.empty() || state == DownloadState::Unavailable) {
            event.state = DownloadState::Unavailable;
            event.error = url.empty() ? "SoundCloud did not return an audio stream"
                                      : "This track is not available for streaming";
            return;
        }
        event.state = state == DownloadState::Preview ? DownloadState::Preview : DownloadState::Ready;

        std::string extension = cacheExtensionFromContentType(mime);
        if (extension.empty()) extension = cacheExtensionFromUrl(url);

        std::error_code code;
        std::filesystem::create_directories(request.downloadDir, code);
        const std::filesystem::path target = request.downloadDir / cacheFileName(track.id, extension);

        // Прогресс пишется не на каждый кусок: событие на 5 % или раз в 0.3 с,
        // иначе очередь событий росла бы быстрее, чем рисуется кадр.
        using Clock = std::chrono::steady_clock;
        auto lastReport = Clock::now();
        int lastPercent = -1;
        const auto progress = [&](std::uint64_t received, std::uint64_t total) {
            const int percent = total > 0 ? static_cast<int>(std::min<std::uint64_t>(100, received * 100 / total)) : 0;
            const auto now = Clock::now();
            const bool due = percent != lastPercent &&
                             (percent % 5 == 0 || now - lastReport >= std::chrono::milliseconds(300));
            if (!due) return;
            lastPercent = percent;
            lastReport = now;
            SourceEvent update;
            update.kind = SourceRequest::Kind::Download;
            update.serial = request.serial;
            update.ok = true;
            update.progress = percent;
            update.finished = false;
            push(std::move(update));
        };

        if (!sc.download(url, target, progress, error, [this]() { return isStopping(); })) {
            event.error = error.empty() ? "Download failed" : error;
            return;
        }

        enforceCacheLimit(target);
        event.ok = true;
        event.progress = 100;
        event.path = target;
    }

    // Загрузки идут своим потоком: поиск и метаданные не ждут скачивание, а
    // одновременно качается один трек, чтобы не забить канал музыке.
    void runDownloads() {
        using platform::DefaultTransport;

        DefaultTransport transport;
        transport.setTimeouts(net.connectTimeoutMs, net.receiveTimeoutMs);
        transport.setUserAgent(net.userAgent);
        transport.setProxy(net.proxy);
        transport.setProxyBypass(net.proxyBypass);

        net::HttpClient http(transport, settingsFor(net));
        source::SoundCloudSource sc(http, authFor(soundcloud));
        sc.setEnabled(soundcloud.enabled);
        source::SoundCloudResolver resolver(http);
        if (!soundcloud.clientId.empty()) resolver.setClientId(soundcloud.clientId);

        for (;;) {
            SourceRequest request;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [this]() { return stopping || !downloads.empty(); });
                if (stopping) return;
                request = std::move(downloads.front());
                downloads.pop_front();
            }
            if (request.kind != SourceRequest::Kind::Download) continue;

            SourceEvent event;
            event.kind = SourceRequest::Kind::Download;
            event.serial = request.serial;
            try {
                downloadOne(sc, resolver, request, event);
            } catch (const std::exception& failure) {
                event.ok = false;
                event.finished = true;
                event.progress = 0;
                event.state = DownloadState::Error;
                event.error = std::string("download: ") + failure.what();
            } catch (...) {
                event.ok = false;
                event.finished = true;
                event.progress = 0;
                event.state = DownloadState::Error;
                event.error = "download: unknown error";
            }
            push(std::move(event));
        }
    }
};

SourceWorker::SourceWorker(NetConfig net, SoundCloudConfig soundcloud, LrcLibConfig lrclib,
                           std::filesystem::path lyricsCacheDir, std::filesystem::path audioCacheDir,
                           int cacheLimitMb)
    : impl_(std::make_unique<Impl>(std::move(net), std::move(soundcloud), std::move(lrclib),
                                   std::move(lyricsCacheDir), std::move(audioCacheDir), cacheLimitMb)) {
    impl_->thread = std::thread([this]() { impl_->run(); });
    impl_->downloadThread = std::thread([this]() { impl_->runDownloads(); });
}

SourceWorker::~SourceWorker() { stop(); }

void SourceWorker::submit(SourceRequest request) {
    const bool download = request.kind == SourceRequest::Kind::Download;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->stopping) return;
        if (download) impl_->downloads.push_back(std::move(request));
        else impl_->jobs.push_back(std::move(request));
    }
    impl_->wake.notify_all();
}

bool SourceWorker::poll(SourceEvent& event) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->events.empty()) return false;
    event = std::move(impl_->events.front());
    impl_->events.pop_front();
    return true;
}

void SourceWorker::stop() {
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stopping = true;
        impl_->jobs.clear();
        impl_->downloads.clear();
    }
    impl_->wake.notify_all();
    if (impl_->thread.joinable()) impl_->thread.join();
    if (impl_->downloadThread.joinable()) impl_->downloadThread.join();
}

}  // namespace slmm
