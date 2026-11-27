#include "app/net_check.h"

#include <algorithm>
#include <chrono>
#include <string>

#include "core/proxy_config.h"
#include "net/http_client.h"
#include "platform/net_transport.h"

namespace slmm {
namespace {

using net::HttpClient;
using net::HttpResponse;
using net::HttpSettings;
using platform::DefaultTransport;

constexpr const char* kDeezerUrl = "https://api.deezer.com/track/3135556";
constexpr const char* kSoundCloudUrl = "https://api.soundcloud.com/";
constexpr const char* kIpUrl = "https://api.ipify.org?format=json";
constexpr int kCheckBudgetMs = 30000;

HttpSettings settingsFor(const NetConfig& config) {
    HttpSettings settings;
    settings.connectTimeoutMs = config.connectTimeoutMs;
    settings.receiveTimeoutMs = config.receiveTimeoutMs;
    settings.requestBudgetMs = config.requestBudgetMs > 0 ? std::min(config.requestBudgetMs, kCheckBudgetMs) : kCheckBudgetMs;
    settings.retries = 0;  // диагностика не должна ждать четыре попытки на адрес
    settings.userAgent = config.userAgent;
    settings.waitBeforeRetry = [](int) {};
    return settings;
}

void prepare(DefaultTransport& transport, const NetConfig& config, bool useProxy) {
    transport.setTimeouts(config.connectTimeoutMs, config.receiveTimeoutMs);
    transport.setUserAgent(config.userAgent);
    if (useProxy) {
        transport.setProxy(config.proxy);
        transport.setProxyBypass(config.proxyBypass);
    } else {
        transport.setProxy(std::string());
        transport.setProxyBypass(std::string());
    }
}

NetCheckEntry probe(DefaultTransport& transport, const NetConfig& config, const std::string& url) {
    NetCheckEntry result;
    HttpClient client(transport, settingsFor(config));
    HttpResponse response;
    std::string error;
    const auto started = std::chrono::steady_clock::now();
    const bool done = client.head(url, response, net::HttpOptions{}, &error);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    result.latencyMs = elapsed.count();
    result.status = response.status;
    // Для проверки доступности важен сам факт ответа: SoundCloud без ключа
    // отвечает 401, но сеть при этом работает.
    if (done || response.status > 0) {
        result.ok = true;
    } else {
        result.error = error.empty() ? "нет ответа" : error;
    }
    return result;
}

std::string parseIp(const std::string& body) {
    const std::size_t field = body.find("\"ip\"");
    if (field == std::string::npos) return {};
    const std::size_t colon = body.find(':', field + 4);
    if (colon == std::string::npos) return {};
    const std::size_t first = body.find('"', colon + 1);
    if (first == std::string::npos) return {};
    const std::size_t last = body.find('"', first + 1);
    if (last == std::string::npos || last == first + 1) return {};
    return body.substr(first + 1, last - first - 1);
}

void annotateProxy(NetCheckEntry& entry, const std::string& label) {
    if (entry.ok) return;
    const std::string text = entry.error.empty() ? "не отвечает" : entry.error;
    entry.error = label + ": " + text;
}

std::string entryLine(const char* host, const NetCheckEntry& entry) {
    std::string line = std::string("    ") + host + " — ";
    if (entry.ok) {
        line += "ок (" + std::to_string(entry.latencyMs) + " мс, HTTP " + std::to_string(entry.status) + ")";
    } else {
        line += "недоступно: " + (entry.error.empty() ? "нет ответа" : entry.error);
    }
    return line;
}

}  // namespace

bool runNetCheck(const NetConfig& config, NetCheckResult& result, std::string& error) {
    result = NetCheckResult{};
    const ProxySpec spec = parseProxy(config.proxy);
    if (!spec.valid) {
        error = "неверный адрес прокси: " + spec.reason;
        return false;
    }

    result.proxyConfigured = spec.mode != ProxyMode::Direct;
    result.proxyLabel = proxyLabel(spec);
    // SOCKS5 умеет запасной OpenSSL-транспорт, поэтому такой прокси тоже проверяем.
    result.proxyAvailable = spec.mode == ProxyMode::Http ||
                            (spec.mode == ProxyMode::Socks5 && DefaultTransport().opensslAvailable());

    DefaultTransport direct;
    prepare(direct, config, false);
    result.directDeezer = probe(direct, config, kDeezerUrl);
    result.directSoundCloud = probe(direct, config, kSoundCloudUrl);
    result.tlsDirect = direct.tlsVersion();
    result.backend = direct.backendName();

    if (result.proxyConfigured) {
        if (result.proxyAvailable) {
            DefaultTransport proxied;
            prepare(proxied, config, true);
            result.proxyDeezer = probe(proxied, config, kDeezerUrl);
            result.proxySoundCloud = probe(proxied, config, kSoundCloudUrl);
            annotateProxy(result.proxyDeezer, result.proxyLabel);
            annotateProxy(result.proxySoundCloud, result.proxyLabel);
            result.tlsProxy = proxied.tlsVersion();
        } else {
            const std::string reason = "SOCKS5 не поддерживается WinHTTP: включите HTTPS-режим WARP";
            result.proxyDeezer.error = reason;
            result.proxySoundCloud.error = reason;
        }
    }

    // Внешний IP и версию TLS смотрим тем же путём, которым пойдёт музыка.
    if (result.proxyAvailable) {
        DefaultTransport proxied;
        prepare(proxied, config, true);
        HttpClient client(proxied, settingsFor(config));
        HttpResponse response;
        std::string requestError;
        if (client.get(kIpUrl, response, net::HttpOptions{}, &requestError)) {
            result.externalIp.ok = true;
            result.externalIpAddress = parseIp(response.body);
            if (!proxied.tlsVersion().empty()) result.tlsProxy = proxied.tlsVersion();
        } else {
            result.externalIp.error = requestError;
            annotateProxy(result.externalIp, result.proxyLabel);
        }
    } else {
        HttpClient client(direct, settingsFor(config));
        HttpResponse response;
        std::string requestError;
        if (client.get(kIpUrl, response, net::HttpOptions{}, &requestError)) {
            result.externalIp.ok = true;
            result.externalIpAddress = parseIp(response.body);
            if (!direct.tlsVersion().empty()) result.tlsDirect = direct.tlsVersion();
        } else {
            result.externalIp.error = requestError;
        }
    }
    return true;
}

std::string formatNetCheck(const NetCheckResult& result) {
    std::string out = "Проверка сети\n  напрямую:\n";
    out += entryLine("api.deezer.com   ", result.directDeezer) + "\n";
    out += entryLine("api.soundcloud.com", result.directSoundCloud) + "\n";

    if (result.proxyConfigured) {
        out += "  через " + result.proxyLabel + ":\n";
        if (result.proxyAvailable) {
            out += entryLine("api.deezer.com   ", result.proxyDeezer) + "\n";
            out += entryLine("api.soundcloud.com", result.proxySoundCloud) + "\n";
        } else {
            out += "    " + (result.proxyDeezer.error.empty() ? std::string("недоступно") : result.proxyDeezer.error) + "\n";
        }
    } else {
        out += "  прокси не настроен\n";
    }

    out += "  внешний IP: ";
    out += result.externalIp.ok && !result.externalIpAddress.empty()
               ? result.externalIpAddress
               : (result.externalIp.error.empty() ? "не определён" : "не определён (" + result.externalIp.error + ")");
    out += "\n";

    std::string tls = result.tlsProxy.empty() ? result.tlsDirect : result.tlsProxy;
    out += "  TLS: " + (tls.empty() ? std::string("не определён") : tls) + "\n";
    if (!result.backend.empty()) out += "  транспорт: " + result.backend + "\n";
    return out;
}

}  // namespace slmm
