#include "source/soundcloud_resolver.h"

#include <algorithm>
#include <regex>
#include <utility>

#include "core/json.h"
#include "net/url.h"
#include "source/soundcloud_api.h"

namespace slmm {
namespace source {
namespace {

// В веб-версии адреса иногда лежат с экранированными слэшами (https:\/\/...).
std::string unescapeSlashes(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == '/') {
            out.push_back('/');
            ++i;
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

// client_id добавляется к подписанному адресу транскодинга, а не заменяет
// уже существующие параметры.
std::string withClientId(std::string url, const std::string& clientId) {
    if (url.find("client_id=") != std::string::npos) return url;
    url += url.find('?') == std::string::npos ? '?' : '&';
    url += "client_id=" + net::encodeFormValue(clientId);
    return url;
}

}  // namespace

std::vector<std::string> scScriptUrlsFromHtml(std::string_view html) {
    const std::string text = unescapeSlashes(html);
    // Список бандлов одинаков у всех треков, поэтому регулярка намеренно узкая:
    // только a-v2.sndcdn.com и только .js.
    static const std::regex pattern(R"(https://a-v2\.sndcdn\.com/assets/[^"'\s]+\.js)");
    std::vector<std::string> urls;
    for (std::sregex_iterator it(text.begin(), text.end(), pattern), end; it != end; ++it) {
        const std::string url = it->str();
        if (std::find(urls.begin(), urls.end(), url) == urls.end()) urls.push_back(url);
    }
    return urls;
}

std::string scClientIdFromJs(std::string_view js) {
    const std::string text(js);
    // Основная форма — client_id:"32 символа". Запасная — client_id=32 символа:
    // в старых бандлах ключ лежит в конфиге подключения, а не в объекте.
    static const std::regex quoted(R"re(client_id\s*:\s*"([A-Za-z0-9]{32})")re");
    static const std::regex assigned(R"re(client_id\s*=\s*([A-Za-z0-9]{32}))re");
    std::smatch match;
    if (std::regex_search(text, match, quoted)) return match[1].str();
    if (std::regex_search(text, match, assigned)) return match[1].str();
    return {};
}

bool parseScTranscodings(std::string_view json, ScTranscoding& out, std::string& error) {
    JsonValue root;
    if (!parseJson(json, root, error)) return false;
    if (root.type != JsonType::Object) {
        error = "ответ resolve — не объект";
        return false;
    }
    const JsonValue* media = root.find("media");
    if (!media || media->type != JsonType::Object) {
        error = "у трека нет media";
        return false;
    }
    const JsonValue* list = media->find("transcodings");
    if (!list || list->type != JsonType::Array || list->items.empty()) {
        error = "у трека нет transcodings";
        return false;
    }

    // Progressive может идти после HLS, поэтому смотрим все записи, а не
    // останавливаемся на первой подходящей.
    ScTranscoding progressive;
    ScTranscoding hls;
    for (const JsonValue& item : list->items) {
        if (item.type != JsonType::Object) continue;
        const std::string url = detail::scString(item, "url");
        if (url.empty()) continue;

        std::string protocol;
        std::string mimeType;
        if (const JsonValue* format = item.find("format"); format && format->type == JsonType::Object) {
            protocol = detail::scString(*format, "protocol");
            mimeType = detail::scString(*format, "mime_type");
        }
        // Без поля format протокол виден по адресу: плейлист HLS — .m3u8.
        if (protocol.empty()) protocol = url.find(".m3u8") != std::string::npos ? "hls" : "progressive";

        if (protocol == "progressive" && progressive.url.empty()) {
            progressive = ScTranscoding{url, protocol, mimeType};
        } else if (protocol == "hls" && hls.url.empty()) {
            hls = ScTranscoding{url, protocol, mimeType};
        }
    }

    if (!progressive.url.empty()) {
        out = std::move(progressive);
        return true;
    }
    if (!hls.url.empty()) {
        out = std::move(hls);
        return true;
    }
    error = "в transcodings нет ни progressive, ни hls";
    return false;
}

SoundCloudResolver::SoundCloudResolver(net::HttpClient& http, SoundCloudResolverOptions options)
    : http_(http), options_(std::move(options)) {}

void SoundCloudResolver::applyProxyOnce() {
    if (options_.proxy.empty() || !options_.applyProxy) return;
    // Транспорт общий на всё приложение, поэтому настройка ставится один раз.
    std::call_once(proxyOnce_, [this]() { options_.applyProxy(options_.proxy); });
}

std::string SoundCloudResolver::clientId() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return clientId_;
}

void SoundCloudResolver::setClientId(std::string clientId) {
    std::lock_guard<std::mutex> lock(mutex_);
    clientId_ = std::move(clientId);
}

void SoundCloudResolver::invalidateClientId() {
    std::lock_guard<std::mutex> lock(mutex_);
    clientId_.clear();
}

bool SoundCloudResolver::get(const std::string& url, const std::string& accept, net::HttpResponse& response,
                             std::string& error) {
    applyProxyOnce();
    net::HttpOptions options;
    options.followRedirects = true;
    options.headers.push_back(net::HttpHeader{"User-Agent", options_.userAgent});
    options.headers.push_back(net::HttpHeader{"Accept", accept});
    if (!options_.acceptLanguage.empty()) {
        options.headers.push_back(net::HttpHeader{"Accept-Language", options_.acceptLanguage});
    }
    return http_.get(url, response, options, &error);
}

bool SoundCloudResolver::scanBundles(std::string& clientId, std::string& error) {
    net::HttpResponse page;
    if (!get(options_.pageUrl, "text/html,application/xhtml+xml", page, error)) {
        error = "SoundCloud: веб-версия недоступна — " + error;
        return false;
    }
    if (page.status != 200) {
        error = "SoundCloud: веб-версия ответила HTTP " + std::to_string(page.status);
        return false;
    }

    const std::vector<std::string> scripts = scScriptUrlsFromHtml(page.body);
    if (scripts.empty()) {
        error = "SoundCloud: в веб-версии нет JS-бандлов";
        return false;
    }

    // Ключ обычно лежит в последних бандлах, поэтому идём с конца списка.
    // Неудачный бандл не повод сдаваться: переходим к следующему.
    const int limit = std::max(1, options_.maxScripts);
    int checked = 0;
    std::string lastError;
    for (auto it = scripts.rbegin(); it != scripts.rend() && checked < limit; ++it, ++checked) {
        net::HttpResponse bundle;
        std::string bundleError;
        if (!get(*it, "application/javascript", bundle, bundleError)) {
            lastError = bundleError;
            continue;
        }
        if (bundle.status != 200) {
            lastError = "HTTP " + std::to_string(bundle.status);
            continue;
        }
        clientId = scClientIdFromJs(bundle.body);
        if (!clientId.empty()) return true;
    }

    error = "SoundCloud: client_id не найден в JS-бандлах";
    if (!lastError.empty()) error += " (" + lastError + ")";
    return false;
}

bool SoundCloudResolver::ensureClientId(std::string& error) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!clientId_.empty()) return true;
    }

    // Пока один поток ходит за ключом, остальные ждут здесь и получают готовый
    // кэш: лишних запросов к веб-версии нет.
    std::lock_guard<std::mutex> fetchLock(fetchMutex_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!clientId_.empty()) return true;
    }

    std::string found;
    if (!scanBundles(found, error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    clientId_ = std::move(found);
    return true;
}

bool SoundCloudResolver::fetchClientId(std::string& error) {
    std::lock_guard<std::mutex> fetchLock(fetchMutex_);
    std::string found;
    if (!scanBundles(found, error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    clientId_ = std::move(found);
    return true;
}

bool SoundCloudResolver::resolveOnce(const std::string& trackUrl, const std::string& clientId, ScStreamResult& out,
                                     int& status) {
    status = 0;
    const std::string resolveUrl =
        options_.apiBase + "/resolve?" + net::buildQuery({{"url", trackUrl}, {"client_id", clientId}});

    net::HttpResponse response;
    const bool delivered = get(resolveUrl, "application/json", response, out.error);
    status = response.status;
    if (!delivered) {
        out.error = "SoundCloud: resolve не удался — " + out.error;
        return false;
    }
    if (response.status != 200) {
        out.error = "SoundCloud: resolve ответил HTTP " + std::to_string(response.status);
        return false;
    }

    ScTranscoding transcoding;
    if (!parseScTranscodings(response.body, transcoding, out.error)) return false;

    net::HttpResponse stream;
    if (!get(withClientId(transcoding.url, clientId), "application/json", stream, out.error)) {
        out.error = "SoundCloud: ссылка на поток не получена — " + out.error;
        return false;
    }
    if (stream.status != 200) {
        out.error = "SoundCloud: поток ответил HTTP " + std::to_string(stream.status);
        return false;
    }

    JsonValue root;
    if (!parseJson(stream.body, root, out.error)) return false;
    const std::string direct = detail::scString(root, "url");
    if (direct.empty()) {
        out.error = "SoundCloud: в ответе потока нет url";
        return false;
    }

    out.url = direct;
    out.protocol = transcoding.protocol;
    out.mimeType = transcoding.mimeType;
    out.ok = true;
    out.error.clear();
    return true;
}

bool SoundCloudResolver::resolveStreamUrl(const std::string& trackUrl, ScStreamResult& out) {
    out = ScStreamResult{};
    if (trackUrl.empty()) {
        out.error = "пустая ссылка SoundCloud";
        return false;
    }

    std::string error;
    if (!ensureClientId(error)) {
        out.error = std::move(error);
        return false;
    }

    int status = 0;
    if (resolveOnce(trackUrl, clientId(), out, status)) return true;

    // 401/403 — ключ отозван или протух. Сбрасываем кэш, берём свежий и
    // повторяем ровно один раз, чтобы не уйти в бесконечный круг.
    if (status != 401 && status != 403) return false;

    invalidateClientId();
    if (!ensureClientId(error)) {
        out.error = std::move(error);
        return false;
    }

    ScStreamResult retry;
    int retryStatus = 0;
    if (resolveOnce(trackUrl, clientId(), retry, retryStatus)) {
        out = std::move(retry);
        return true;
    }
    out = std::move(retry);
    return false;
}

std::future<ScStreamResult> SoundCloudResolver::resolveStreamUrlAsync(std::string trackUrl) {
    return std::async(std::launch::async, [this, trackUrl = std::move(trackUrl)]() {
        ScStreamResult result;
        resolveStreamUrl(trackUrl, result);
        return result;
    });
}

}  // namespace source
}  // namespace slmm
