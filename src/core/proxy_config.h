#pragma once

// Разбор строки прокси из настроек. Чистая логика без windows.h: один и тот же
// разбор используют WinHTTP-транспорт, диагностика сети и тесты.
//
// Поддерживаемые формы:
//   ""                       — напрямую;
//   http://host[:port]       — обычный HTTP/HTTPS-прокси (в том числе WARP Local proxy);
//   socks5://host[:port]     — SOCKS5, схема разбирается, но WinHTTP её не умеет.

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace slmm {

enum class ProxyMode { Direct, Http, Socks5, Invalid };

struct ProxySpec {
    ProxyMode mode = ProxyMode::Invalid;
    std::string host;
    int port = 0;
    bool valid = false;
    std::string reason;  // почему разбор не удался
};

inline int defaultProxyPort(ProxyMode mode) {
    switch (mode) {
        case ProxyMode::Http: return 80;
        case ProxyMode::Socks5: return 1080;
        default: return 0;
    }
}

inline std::string_view proxyModeName(ProxyMode mode) {
    switch (mode) {
        case ProxyMode::Direct: return "прямо";
        case ProxyMode::Http: return "http";
        case ProxyMode::Socks5: return "socks5";
        case ProxyMode::Invalid: return "неверный";
    }
    return "неверный";
}

namespace detail {

inline std::string_view trimView(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    return value;
}

inline std::string lowerAscii(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (const char c : value) {
        const unsigned char byte = static_cast<unsigned char>(c);
        result.push_back(static_cast<char>(byte >= 'A' && byte <= 'Z' ? byte - 'A' + 'a' : byte));
    }
    return result;
}

inline bool wildcardMatch(std::string_view value, std::string_view pattern) {
    std::size_t valueAt = 0;
    std::size_t patternAt = 0;
    std::size_t star = std::string_view::npos;
    std::size_t retry = 0;
    while (valueAt < value.size()) {
        if (patternAt < pattern.size() && (pattern[patternAt] == '?' || pattern[patternAt] == value[valueAt])) {
            ++valueAt;
            ++patternAt;
        } else if (patternAt < pattern.size() && pattern[patternAt] == '*') {
            star = patternAt++;
            retry = valueAt;
        } else if (star != std::string_view::npos) {
            patternAt = star + 1;
            valueAt = ++retry;
        } else {
            return false;
        }
    }
    while (patternAt < pattern.size() && pattern[patternAt] == '*') ++patternAt;
    return patternAt == pattern.size();
}

}  // namespace detail

inline ProxySpec parseProxy(std::string_view value) {
    ProxySpec spec;
    const std::string_view text = detail::trimView(value);
    if (text.empty()) {
        spec.mode = ProxyMode::Direct;
        spec.valid = true;
        return spec;
    }

    const std::size_t mark = text.find("://");
    if (mark == std::string_view::npos) {
        spec.reason = "нет схемы: нужен http:// или socks5://";
        return spec;
    }
    const std::string scheme = detail::lowerAscii(text.substr(0, mark));
    ProxyMode mode = ProxyMode::Invalid;
    if (scheme == "http" || scheme == "https") mode = ProxyMode::Http;
    else if (scheme == "socks5" || scheme == "socks5h") mode = ProxyMode::Socks5;
    if (mode == ProxyMode::Invalid) {
        spec.reason = "неизвестная схема: " + scheme;
        return spec;
    }

    std::string_view authority = text.substr(mark + 3);
    const std::size_t cut = authority.find_first_of("/?#");
    if (cut != std::string_view::npos) authority = authority.substr(0, cut);
    if (authority.empty()) {
        spec.reason = "не указан адрес прокси";
        return spec;
    }
    if (authority.find('@') != std::string_view::npos) {
        spec.reason = "прокси с авторизацией не поддерживаются";
        return spec;
    }

    std::string_view host;
    std::string_view portText;
    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) {
            spec.reason = "не закрыта скобка в IPv6-адресе";
            return spec;
        }
        host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') {
                spec.reason = "после IPv6-адреса нужен порт через ':'";
                return spec;
            }
            portText = authority.substr(close + 2);
        }
    } else {
        const std::size_t colon = authority.rfind(':');
        if (colon == std::string_view::npos) host = authority;
        else {
            host = authority.substr(0, colon);
            portText = authority.substr(colon + 1);
        }
    }
    if (host.empty()) {
        spec.reason = "не указан адрес прокси";
        return spec;
    }

    int port = defaultProxyPort(mode);
    if (!portText.empty()) {
        long long value = 0;
        for (const char c : portText) {
            if (c < '0' || c > '9') {
                spec.reason = "неверный порт прокси";
                return spec;
            }
            value = value * 10 + (c - '0');
            if (value > 65535) {
                spec.reason = "порт прокси вне диапазона";
                return spec;
            }
        }
        if (value <= 0) {
            spec.reason = "порт прокси вне диапазона";
            return spec;
        }
        port = static_cast<int>(value);
    }

    spec.mode = mode;
    spec.host = std::string(host);
    spec.port = port;
    spec.valid = true;
    return spec;
}

// Адрес в формате host:port, понятном WinHTTP и человеку. IPv6 берётся в скобки.
inline std::string proxyEndpoint(const ProxySpec& spec) {
    if (!spec.valid || spec.mode == ProxyMode::Direct) return {};
    const std::string host = spec.host.find(':') != std::string::npos ? "[" + spec.host + "]" : spec.host;
    return host + ":" + std::to_string(spec.port);
}

// Читаемое название для сообщений: «HTTP-прокси 127.0.0.1:40000».
inline std::string proxyLabel(const ProxySpec& spec) {
    if (!spec.valid) return "прокси";
    if (spec.mode == ProxyMode::Direct) return "прямое соединение";
    const char* name = spec.mode == ProxyMode::Http ? "HTTP-прокси" : "SOCKS5-прокси";
    return std::string(name) + " " + proxyEndpoint(spec);
}

// Пресета WARP Local proxy: одна кнопка подставляет этот адрес, порт правится.
constexpr int kWarpProxyPort = 40000;

inline std::string warpLocalProxy(int port = kWarpProxyPort) {
    port = std::clamp(port, 1, 65535);
    return "http://127.0.0.1:" + std::to_string(port);
}

// Проверка списка proxyBypass: «127.0.0.1;localhost;192.168.*». WinHTTP умеет
// <&local>, а этот помощник нужен диагностике и тестам, чтобы решать, идёт ли
// конкретный хост мимо прокси.
inline bool proxyBypassMatches(std::string_view host, std::string_view bypass) {
    const std::string lowerHost = detail::lowerAscii(host);
    std::size_t position = 0;
    while (position <= bypass.size()) {
        const std::size_t end = bypass.find_first_of(";, ", position);
        const std::size_t length = end == std::string_view::npos ? bypass.size() - position : end - position;
        std::string_view entry = detail::trimView(bypass.substr(position, length));
        if (!entry.empty()) {
            if (entry == "<local>" && lowerHost.find('.') == std::string::npos) return true;
            if (detail::wildcardMatch(lowerHost, detail::lowerAscii(entry))) return true;
        }
        if (end == std::string_view::npos) break;
        position = end + 1;
    }
    return false;
}

}  // namespace slmm
