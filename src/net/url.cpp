#include "net/url.h"

#include <algorithm>
#include <cctype>

namespace slmm {
namespace net {
namespace {

// Символы, которые не нужно кодировать: unreserved по RFC 3986.
bool isUnreserved(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
           c == '_' || c == '~';
}

// Подразделители RFC 3986: ! $ & ' ( ) * + , ; =
bool isSubDelimiter(unsigned char c) {
    switch (c) {
        case '!':
        case '$':
        case '&':
        case '\'':
        case '(':
        case ')':
        case '*':
        case '+':
        case ',':
        case ';':
        case '=': return true;
        default: return false;
    }
}

int hexValue(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string encodeWith(std::string_view text, bool allowPathChars) {
    static const char* digits = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (const char raw : text) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (isUnreserved(c)) {
            out.push_back(raw);
        } else if (allowPathChars && (isSubDelimiter(c) || c == '/' || c == ':' || c == '@')) {
            out.push_back(raw);
        } else {
            out.push_back('%');
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 0x0F]);
        }
    }
    return out;
}

std::string trim(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return std::string(text.substr(begin, end - begin));
}

std::string toLower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// Отрезает хвост по первому из знаков. Возвращает false, если знак не найден.
bool cutAt(std::string_view text, char mark, std::string_view& head, std::string_view& tail) {
    const std::size_t position = text.find(mark);
    if (position == std::string_view::npos) return false;
    head = text.substr(0, position);
    tail = text.substr(position + 1);
    return true;
}

// Хост и порт из authority. Возвращает false, если порт не число.
bool parseHostPort(std::string_view authority, Url& out) {
    std::string_view userInfo;
    std::string_view hostPort = authority;
    const std::size_t at = authority.rfind('@');
    if (at != std::string_view::npos) {
        userInfo = authority.substr(0, at);
        hostPort = authority.substr(at + 1);
    }
    out.userInfo = std::string(userInfo);

    std::string_view host = hostPort;
    std::string_view port;
    if (!hostPort.empty() && hostPort.front() == '[') {
        const std::size_t close = hostPort.find(']');
        if (close == std::string_view::npos) return false;
        host = hostPort.substr(1, close - 1);
        const std::string_view rest = hostPort.substr(close + 1);
        if (!rest.empty()) {
            if (rest.front() != ':') return false;
            port = rest.substr(1);
        }
    } else {
        const std::size_t colon = hostPort.rfind(':');
        if (colon != std::string_view::npos) {
            host = hostPort.substr(0, colon);
            port = hostPort.substr(colon + 1);
        }
    }

    if (host.empty()) return false;
    out.host = toLower(host);

    if (!port.empty()) {
        if (port.size() > 5) return false;
        int value = 0;
        for (const char c : port) {
            if (c < '0' || c > '9') return false;
            value = value * 10 + (c - '0');
        }
        if (value <= 0 || value > 65535) return false;
        out.port = value;
    }
    return true;
}

}  // namespace

int defaultPortForScheme(std::string_view scheme) {
    const std::string name = toLower(scheme);
    if (name == "http" || name == "ws") return 80;
    if (name == "https" || name == "wss") return 443;
    if (name == "socks5" || name == "socks5h") return 1080;
    return 0;
}

bool parseUrl(std::string_view text, Url& out) {
    out = Url{};
    const std::string trimmed = trim(text);
    if (trimmed.empty()) return false;

    const std::size_t colon = trimmed.find(':');
    if (colon == std::string::npos || colon == 0) return false;
    for (std::size_t i = 0; i < colon; ++i) {
        const char c = trimmed[i];
        const bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        const bool digit = c >= '0' && c <= '9';
        if (!alpha && !(digit && i > 0) && c != '+' && c != '-' && c != '.') return false;
    }

    Url result;
    result.scheme = toLower(std::string_view(trimmed).substr(0, colon));
    std::string_view rest = trimmed;
    rest.remove_prefix(colon + 1);

    if (rest.size() >= 2 && rest[0] == '/' && rest[1] == '/') {
        rest.remove_prefix(2);
        std::string_view authority;
        std::string_view tail = rest;
        const std::size_t slash = rest.find_first_of("/?#");
        if (slash == std::string_view::npos) {
            authority = rest;
            tail = std::string_view();
        } else {
            authority = rest.substr(0, slash);
            tail = rest.substr(slash);
        }
        if (!parseHostPort(authority, result)) return false;

        std::string_view pathAndMore = tail;
        std::string_view fragment;
        if (cutAt(pathAndMore, '#', pathAndMore, fragment)) result.fragment = std::string(fragment);
        std::string_view query;
        if (cutAt(pathAndMore, '?', pathAndMore, query)) result.query = std::string(query);
        result.path = pathAndMore.empty() ? "/" : std::string(pathAndMore);
    } else {
        // Схема без авторитета: spotify:track:ID, mailto:...
        result.opaque = true;
        std::string_view pathAndMore = rest;
        std::string_view fragment;
        if (cutAt(pathAndMore, '#', pathAndMore, fragment)) result.fragment = std::string(fragment);
        std::string_view query;
        if (cutAt(pathAndMore, '?', pathAndMore, query)) result.query = std::string(query);
        result.path = std::string(pathAndMore);
    }

    result.valid = true;
    out = result;
    return true;
}

std::string buildUrl(const Url& url) {
    std::string out = url.scheme;
    out += ':';
    if (!url.opaque) {
        out += "//";
        if (!url.userInfo.empty()) {
            out += url.userInfo;
            out += '@';
        }
        const bool ipv6 = url.host.find(':') != std::string::npos;
        if (ipv6) {
            out += '[';
            out += url.host;
            out += ']';
        } else {
            out += url.host;
        }
        if (url.port != 0 && url.port != defaultPortForScheme(url.scheme)) {
            out += ':';
            out += std::to_string(url.port);
        }
    }
    out += url.path;
    if (!url.query.empty()) {
        out += '?';
        out += url.query;
    }
    if (!url.fragment.empty()) {
        out += '#';
        out += url.fragment;
    }
    return out;
}

std::string percentEncode(std::string_view text) { return encodeWith(text, false); }

std::string percentEncodePath(std::string_view text) { return encodeWith(text, true); }

std::string percentDecode(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            const int high = hexValue(static_cast<unsigned char>(text[i + 1]));
            const int low = hexValue(static_cast<unsigned char>(text[i + 2]));
            if (high >= 0 && low >= 0) {
                out.push_back(static_cast<char>(high * 16 + low));
                i += 2;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

std::string encodeFormValue(std::string_view text) {
    static const char* digits = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (const char raw : text) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (isUnreserved(c)) {
            out.push_back(raw);
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 0x0F]);
        }
    }
    return out;
}

std::string decodeFormValue(std::string_view text) {
    std::string decoded = percentDecode(text);
    std::replace(decoded.begin(), decoded.end(), '+', ' ');
    return decoded;
}

std::string buildQuery(const std::vector<QueryParam>& params) {
    std::string out;
    for (const QueryParam& param : params) {
        if (!out.empty()) out += '&';
        out += encodeFormValue(param.name);
        out += '=';
        out += encodeFormValue(param.value);
    }
    return out;
}

bool parseQuery(std::string_view query, std::vector<QueryParam>& out) {
    out.clear();
    if (query.empty()) return true;
    std::size_t position = 0;
    while (position <= query.size()) {
        const std::size_t end = query.find('&', position);
        const std::size_t stop = end == std::string_view::npos ? query.size() : end;
        const std::string_view piece = query.substr(position, stop - position);
        position = stop + 1;
        if (piece.empty()) continue;
        const std::size_t equals = piece.find('=');
        QueryParam param;
        if (equals == std::string_view::npos) {
            param.name = decodeFormValue(piece);
        } else {
            param.name = decodeFormValue(piece.substr(0, equals));
            param.value = decodeFormValue(piece.substr(equals + 1));
        }
        out.push_back(std::move(param));
    }
    return true;
}

std::string queryValue(const std::vector<QueryParam>& params, std::string_view name) {
    for (const QueryParam& param : params) {
        if (param.name == name) return param.value;
    }
    return std::string();
}

std::string hostForHeader(const Url& url) {
    std::string out;
    const bool ipv6 = url.host.find(':') != std::string::npos;
    if (ipv6) {
        out += '[';
        out += url.host;
        out += ']';
    } else {
        out = url.host;
    }
    if (url.port != 0 && url.port != defaultPortForScheme(url.scheme)) {
        out += ':';
        out += std::to_string(url.port);
    }
    return out;
}

std::string resolveRedirect(const std::string& base, const std::string& location) {
    const std::string trimmed = trim(location);
    if (trimmed.empty()) return base;
    if (trimmed.find("://") != std::string::npos) return trimmed;

    Url baseUrl;
    if (!parseUrl(base, baseUrl)) return trimmed;

    if (trimmed.compare(0, 2, "//") == 0) return baseUrl.scheme + ":" + trimmed;

    if (!trimmed.empty() && trimmed.front() == '/') {
        Url target = baseUrl;
        target.path = trimmed;
        target.query.clear();
        target.fragment.clear();
        return buildUrl(target);
    }

    // Относительный адрес: относительно папки текущего пути.
    Url target = baseUrl;
    std::string folder = baseUrl.path;
    const std::size_t slash = folder.rfind('/');
    folder = slash == std::string::npos ? "/" : folder.substr(0, slash + 1);
    target.path = folder + trimmed;
    target.query.clear();
    target.fragment.clear();
    return buildUrl(target);
}

}  // namespace net
}  // namespace slmm
