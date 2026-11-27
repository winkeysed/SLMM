#include "source/soundcloud_source.h"

#include <algorithm>
#include <vector>

#include "net/url.h"

namespace slmm {
namespace source {
namespace {

std::string apiUrl(const SoundCloudAuthConfig& config, std::string_view path) {
    return config.apiBase + std::string(path);
}

std::string statusError(int status) {
    return "SoundCloud: " + std::string(scErrorKindName(scErrorKindForStatus(status))) + " (HTTP " +
           std::to_string(status) + ")";
}

std::string endpointId(std::string_view id) {
    return net::encodeFormValue(id);
}

// client_id добавляется к готовому адресу next_href, если его там ещё нет.
std::string withClientId(std::string url, std::string_view clientId) {
    if (url.find("client_id=") != std::string::npos) return url;
    url += url.find('?') == std::string::npos ? '?' : '&';
    url += "client_id=" + net::encodeFormValue(clientId);
    return url;
}

}  // namespace

void SoundCloudSource::setPublicClientId(std::string clientId) {
    publicClientId_ = std::move(clientId);
}

std::string SoundCloudSource::publicApiUrl(std::string_view path) const {
    return publicApiBase_ + std::string(path);
}

bool SoundCloudSource::publicGet(const std::string& url, net::HttpResponse& response, std::string& error) {
    net::HttpOptions options;
    options.followRedirects = true;
    options.headers.push_back(net::HttpHeader{"Accept", "application/json"});
    if (publicClientId_.empty()) {
        error = "SoundCloud: не задан публичный client_id";
        return false;
    }
    return http_.get(withClientId(url, publicClientId_), response, options, &error);
}

bool SoundCloudSource::ensureToken(std::string& error) {
    if (scTokenValid(tokens_, currentUnixMs())) return true;
    if (!refreshToken(error)) return false;
    return scTokenValid(tokens_, currentUnixMs());
}

bool SoundCloudSource::refreshToken(std::string& error) {
    // Refresh одноразовый: есть refresh_token — обновляем, иначе берём новый
    // токен по Client Credentials. Публичного client_id достаточно для поиска.
    if (!tokens_.refreshToken.empty()) {
        return soundcloudRefreshToken(http_, config_, currentUnixMs(), tokens_, error);
    }
    if (config_.clientId.empty()) {
        error = "SoundCloud: не задан client_id — нечем получить токен";
        return false;
    }
    return soundcloudClientCredentials(http_, config_, currentUnixMs(), tokens_, error);
}

bool SoundCloudSource::authedGet(const std::string& url, bool followRedirects, net::HttpResponse& response,
                                 std::string& error) {    if (!ensureToken(error)) return false;

    net::HttpOptions options;
    options.followRedirects = followRedirects;
    options.headers.push_back(net::HttpHeader{"Authorization", "Bearer " + tokens_.accessToken});
    options.headers.push_back(net::HttpHeader{"Accept", "application/json"});

    if (http_.get(url, response, options, &error)) return true;

    // 401 — токен отозван или истёк раньше срока. Обновляем один раз и повторяем.
    if (response.status != 401) return false;
    if (!refreshToken(error)) return false;

    response = net::HttpResponse{};
    options.headers.front().value = "Bearer " + tokens_.accessToken;
    return http_.get(url, response, options, &error);
}

bool SoundCloudSource::resolve(const SourceLink& link, std::vector<SourceTrack>& out, std::string& error) {
    const std::string target = link.id.empty() ? link.url : link.id;
    if (target.empty()) {
        error = "пустая ссылка SoundCloud";
        return false;
    }

    net::HttpResponse response;
    if (usesPublicApi()) {
        // Публичный api-v2: ключ из веб-версии уходит параметром client_id,
        // Authorization не нужен.
        const std::string url =
            publicApiUrl("/resolve?") + net::buildQuery({{"url", target}, {"format", "json"}});
        if (!publicGet(url, response, error)) {
            if (response.status != 0) error = statusError(response.status);
            return false;
        }
    } else {
        std::vector<net::QueryParam> params = {{"url", target}, {"format", "json"}};
        const std::string url = apiUrl(config_, "/resolve?" + net::buildQuery(params));
        if (!authedGet(url, true, response, error)) {
            if (response.status != 0) error = statusError(response.status);
            return false;
        }
    }

    std::vector<ScTrackInfo> tracks;
    if (!parseScResolveResponse(response.body, tracks, error)) return false;
    for (const ScTrackInfo& info : tracks) out.push_back(info.toSourceTrack());
    return !out.empty();
}

bool SoundCloudSource::search(const std::string& query, const SourceSearchOptions& options, SourceSearchResult& out,
                              std::string& error) {
    std::string url;
    if (options.page.compare(0, 4, "http") == 0) {
        // next_href от SoundCloud — уже готовый адрес со всеми параметрами.
        url = options.page;
    } else if (usesPublicApi()) {
        // Публичный поиск живёт на /search/tracks, а не на /tracks.
        std::vector<net::QueryParam> params = {
            {"q", query},
            {"limit", std::to_string(std::max(1, std::min(options.limit, 200)))},
            {"linked_partitioning", "1"},
        };
        if (!options.page.empty()) params.push_back({"offset", options.page});
        url = publicApiUrl("/search/tracks?") + net::buildQuery(params);
    } else {
        std::vector<net::QueryParam> params = {
            {"q", query},
            {"limit", std::to_string(std::max(1, std::min(options.limit, 200)))},
            {"access", "playable"},
            {"linked_partitioning", "1"},
        };
        if (!options.page.empty()) params.push_back({"offset", options.page});
        url = apiUrl(config_, "/tracks?" + net::buildQuery(params));
    }

    net::HttpResponse response;
    const bool fetched = usesPublicApi() ? publicGet(url, response, error) : authedGet(url, true, response, error);
    if (!fetched) {
        if (response.status != 0) error = statusError(response.status);
        return false;
    }

    std::vector<ScTrackInfo> tracks;
    if (!parseScSearchResponse(response.body, tracks, out.nextPage, error)) return false;
    for (const ScTrackInfo& info : tracks) out.tracks.push_back(info.toSourceTrack());
    return true;
}

bool SoundCloudSource::trackInfo(const std::string& id, SourceTrack& out, std::string& error) {
    if (id.empty()) {
        error = "пустой id трека SoundCloud";
        return false;
    }
    net::HttpResponse response;
    const std::string url = usesPublicApi() ? publicApiUrl("/tracks/" + endpointId(id))
                                            : apiUrl(config_, "/tracks/" + endpointId(id));
    const bool fetched = usesPublicApi() ? publicGet(url, response, error) : authedGet(url, true, response, error);
    if (!fetched) {
        if (response.status != 0) error = statusError(response.status);
        return false;
    }
    ScTrackInfo info;
    if (!parseScTrackResponse(response.body, info, error)) return false;
    out = info.toSourceTrack();
    return true;
}

bool SoundCloudSource::streamUrl(const SourceTrack& track, std::string& url, DownloadState& state,
                                 std::string& error) {
    // В SourceTrack нет поля access, поэтому пере спрашиваем свежие метаданные:
    // blocked и preview — отдельные состояния, а не ошибка.
    ScTrackInfo info;
    {
        net::HttpResponse response;
        const std::string sourceUrl = usesPublicApi() ? publicApiUrl("/tracks/" + endpointId(track.id))
                                                      : apiUrl(config_, "/tracks/" + endpointId(track.id));
        const bool fetched = usesPublicApi() ? publicGet(sourceUrl, response, error)
                                             : authedGet(sourceUrl, true, response, error);
        if (!fetched) {
            if (response.status != 0) error = statusError(response.status);
            return false;
        }
        if (!parseScTrackResponse(response.body, info, error)) return false;
    }

    state = downloadStateForAccess(info.access);
    if (info.access == ScAccess::Blocked) {
        url.clear();
        return true;  // недоступен по лицензии/региону — не сетевая ошибка
    }
    if (info.access == ScAccess::Preview) {
        url = info.previewUrl;
        state = DownloadState::Preview;
        return !url.empty();
    }

    // /stream отвечает 302 на подписанный CDN-адрес; редирект не идём, чтобы
    // не качать аудио вместо JSON.
    net::HttpResponse response;
    const std::string streamUrl = usesPublicApi() ? publicApiUrl("/tracks/" + endpointId(info.id) + "/stream")
                                                  : apiUrl(config_, "/tracks/" + endpointId(info.id) + "/stream");
    const bool fetched =
        usesPublicApi() ? publicGet(streamUrl, response, error) : authedGet(streamUrl, false, response, error);
    if (!fetched) {
        if (response.status != 0) error = statusError(response.status);
        return false;
    }
    if ((response.status == 301 || response.status == 302 || response.status == 303 || response.status == 307 ||
         response.status == 308) &&
        response.hasHeader("Location")) {
        url = response.headerValue("Location");
        state = DownloadState::Ready;
        return true;
    }
    std::string location;
    if (!parseScStreamResponse(response.body, location, error)) return false;
    url = std::move(location);
    state = DownloadState::Ready;
    return true;
}

bool SoundCloudSource::download(const std::string& url, const std::filesystem::path& target,
                                std::function<void(std::uint64_t, std::uint64_t)> progress, std::string& error,
                                std::function<bool()> cancelled) {
    net::HttpOptions options;
    options.progress = std::move(progress);
    options.cancelled = std::move(cancelled);
    // Аудио не должно упираться в лимит тела ответа, рассчитанный на JSON:
    // иначе файл длиннее ~8 МБ считался бы «слишком большим ответом».
    options.maxBodyBytes = 1u << 30;
    return http_.download(url, target, options, &error);
}

}  // namespace source
}  // namespace slmm
