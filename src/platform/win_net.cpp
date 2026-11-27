#include "platform/win_net.h"

#include <windows.h>
#include <schannel.h>
#include <winhttp.h>

#include <cstring>

#include "core/proxy_config.h"
#include "net/url.h"
#include "platform/win_files.h"

namespace slmm {
namespace platform {
namespace {

// MinGW объявляет Unicode-версии WinHTTP без суффикса W, MSVC — с ним.
#ifdef _MSC_VER
#define SLMM_WinHttpOpen WinHttpOpenW
#define SLMM_WinHttpConnect WinHttpConnectW
#define SLMM_WinHttpOpenRequest WinHttpOpenRequestW
#define SLMM_WinHttpAddRequestHeaders WinHttpAddRequestHeadersW
#define SLMM_WinHttpSendRequest WinHttpSendRequestW
#define SLMM_WinHttpReceiveResponse WinHttpReceiveResponseW
#define SLMM_WinHttpQueryHeaders WinHttpQueryHeadersW
#else
#define SLMM_WinHttpOpen WinHttpOpen
#define SLMM_WinHttpConnect WinHttpConnect
#define SLMM_WinHttpOpenRequest WinHttpOpenRequest
#define SLMM_WinHttpAddRequestHeaders WinHttpAddRequestHeaders
#define SLMM_WinHttpSendRequest WinHttpSendRequest
#define SLMM_WinHttpReceiveResponse WinHttpReceiveResponse
#define SLMM_WinHttpQueryHeaders WinHttpQueryHeaders
#endif

using net::HttpErrorKind;
using net::HttpRequest;

// Заголовки, которые WinHTTP считает своими: своими их не прислать.
bool isForbiddenHeader(std::string_view name) {
    return name == "Host" || name == "Content-Length" || name == "Connection" || name == "Transfer-Encoding" ||
           name == "Accept-Encoding" || name == "Upgrade" || name == "Proxy-Connection" || name == "Proxy-Authenticate";
}

HttpErrorKind classifyWinHttpError(DWORD code, bool duringRead) {
    switch (code) {
        case ERROR_WINHTTP_TIMEOUT:
            return duringRead ? HttpErrorKind::ReceiveTimeout : HttpErrorKind::ConnectTimeout;
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: return HttpErrorKind::DnsError;
        case ERROR_WINHTTP_SECURE_FAILURE:
        case ERROR_WINHTTP_SECURE_CHANNEL_ERROR:
        case ERROR_WINHTTP_SECURE_INVALID_CA:
        case ERROR_WINHTTP_SECURE_INVALID_CERT:
        case ERROR_WINHTTP_SECURE_CERT_DATE_INVALID:
        case ERROR_WINHTTP_SECURE_CERT_CN_INVALID:
        case ERROR_WINHTTP_SECURE_CERT_REV_FAILED:
        case ERROR_WINHTTP_SECURE_CERT_WRONG_USAGE: return HttpErrorKind::TlsError;
        case ERROR_WINHTTP_SECURE_FAILURE_PROXY: return HttpErrorKind::ProxyError;
#ifdef ERROR_WINHTTP_PROXY_AUTH_REQUIRED
        case ERROR_WINHTTP_PROXY_AUTH_REQUIRED: return HttpErrorKind::ProxyError;
#endif
        case ERROR_WINHTTP_BAD_AUTO_PROXY_SCRIPT:
        case ERROR_WINHTTP_UNABLE_TO_DOWNLOAD_SCRIPT:
        case ERROR_WINHTTP_AUTO_PROXY_SERVICE_ERROR: return HttpErrorKind::ProxyError;
        case ERROR_WINHTTP_CONNECTION_ERROR:
        case ERROR_WINHTTP_CANNOT_CONNECT: return HttpErrorKind::ConnectionLost;
        case ERROR_WINHTTP_OPERATION_CANCELLED: return HttpErrorKind::Cancelled;
        case ERROR_WINHTTP_INVALID_URL:
        case ERROR_WINHTTP_UNRECOGNIZED_SCHEME: return HttpErrorKind::InvalidUrl;
        default: break;
    }
    return duringRead ? HttpErrorKind::ConnectionLost : HttpErrorKind::Unknown;
}

// Версия TLS берётся из состояния защищённого соединения сразу после ответа:
// позже дескриптор запроса закрывается, и этот вопрос уже не задать.
std::string detectTlsVersion(HINTERNET request) {
    WINHTTP_SECURITY_INFO info{};
    DWORD size = sizeof(info);
    if (!WinHttpQueryOption(request, WINHTTP_OPTION_SECURITY_INFO, &info, &size)) return {};
    const DWORD protocol = info.ConnectionInfo.dwProtocol;
#ifdef SP_PROT_TLS1_3_CLIENT
    if (protocol & SP_PROT_TLS1_3_CLIENT) return "1.3";
#endif
#ifdef SP_PROT_TLS1_2_CLIENT
    if (protocol & SP_PROT_TLS1_2_CLIENT) return "1.2";
#endif
#ifdef SP_PROT_TLS1_1_CLIENT
    if (protocol & SP_PROT_TLS1_1_CLIENT) return "1.1";
#endif
#ifdef SP_PROT_TLS1_0_CLIENT
    if (protocol & SP_PROT_TLS1_0_CLIENT) return "1.0";
#endif
    return {};
}

}  // namespace

struct WinHttpTransport::State {
    HINTERNET session = nullptr;
    HINTERNET connect = nullptr;
    HINTERNET request = nullptr;
    int status = 0;
    std::vector<net::HttpHeader> headers;
    std::string userAgent = "SLMM/1.0";
    std::string proxy;
    std::string proxyBypass;
    bool proxyApplied = false;
    std::string tlsVersion;
    int connectTimeoutMs = 15000;
    int receiveTimeoutMs = 30000;
};

WinHttpTransport::WinHttpTransport() : state_(std::make_unique<State>()) {}

WinHttpTransport::~WinHttpTransport() {
    close();
    if (state_->session) {
        WinHttpCloseHandle(state_->session);
        state_->session = nullptr;
    }
}

void WinHttpTransport::setTimeouts(int connectTimeoutMs, int receiveTimeoutMs) {
    state_->connectTimeoutMs = connectTimeoutMs > 0 ? connectTimeoutMs : 15000;
    state_->receiveTimeoutMs = receiveTimeoutMs > 0 ? receiveTimeoutMs : 30000;
}

void WinHttpTransport::setUserAgent(std::string userAgent) {
    if (!userAgent.empty()) state_->userAgent = std::move(userAgent);
}

void WinHttpTransport::setProxy(std::string proxy) {
    if (proxy == state_->proxy) return;
    state_->proxy = std::move(proxy);
    state_->proxyApplied = false;
}

void WinHttpTransport::setProxyBypass(std::string bypass) {
    if (bypass == state_->proxyBypass) return;
    state_->proxyBypass = std::move(bypass);
    state_->proxyApplied = false;
}

std::string WinHttpTransport::tlsVersion() const { return state_->tlsVersion; }

// Сессия и прокси: один раз на транспорт, proxy — при каждой смене.
bool WinHttpTransport::ensureSession(HttpErrorKind& error, std::string& message) {
    if (!state_->session) {
        const std::wstring agent = utf8ToWide(state_->userAgent);
        // Прокси задаётся только настройкой SLMM: системный прокси сюда не
        // попадает, иначе проверка «напрямую» на самом деле шла бы через него.
        state_->session = SLMM_WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
        if (!state_->session) {
            error = HttpErrorKind::Unknown;
            message = "не удалось открыть сетевую сессию";
            return false;
        }
    }

    const int resolve = state_->connectTimeoutMs;
    const int connect = state_->connectTimeoutMs;
    const int send = state_->receiveTimeoutMs;
    const int receive = state_->receiveTimeoutMs;
    WinHttpSetTimeouts(state_->session, resolve, connect, send, receive);

    if (!state_->proxyApplied) {
        state_->proxyApplied = true;
        const ProxySpec spec = parseProxy(state_->proxy);
        if (!spec.valid) {
            error = HttpErrorKind::ProxyError;
            message = "неверный адрес прокси: " + spec.reason;
            return false;
        }

        WINHTTP_PROXY_INFO info{};
        std::wstring proxyName;
        std::wstring bypassName;
        if (spec.mode == ProxyMode::Direct) {
            // Прокси мог быть задан раньше и затем стёрт: сессию надо вернуть
            // к прямому соединению, а не оставить старый WINHTTP_OPTION_PROXY.
            info.dwAccessType = WINHTTP_ACCESS_TYPE_NO_PROXY;
        } else {
            if (spec.mode == ProxyMode::Socks5) {
                error = HttpErrorKind::ProxyError;
                message = "SOCKS5 не поддерживается WinHTTP: включите HTTPS-режим WARP (Local proxy)";
                return false;
            }
            info.dwAccessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
            proxyName = utf8ToWide(proxyEndpoint(spec));
            info.lpszProxy = proxyName.data();
            if (!state_->proxyBypass.empty()) {
                bypassName = utf8ToWide(state_->proxyBypass);
                info.lpszProxyBypass = bypassName.data();
            }
        }
        if (!WinHttpSetOption(state_->session, WINHTTP_OPTION_PROXY, &info, sizeof(info))) {
            error = HttpErrorKind::ProxyError;
            message = "прокси не принят системой";
            return false;
        }
    }
    return true;
}

bool WinHttpTransport::open(const HttpRequest& request, HttpErrorKind& error, std::string& message) {
    close();
    state_->tlsVersion.clear();

    net::Url url;
    if (!net::parseUrl(request.url, url) || url.opaque || url.host.empty()) {
        error = HttpErrorKind::InvalidUrl;
        message = "неверный адрес";
        return false;
    }
    if (url.scheme != "http" && url.scheme != "https") {
        error = HttpErrorKind::InvalidUrl;
        message = "поддерживаются только http и https";
        return false;
    }
    if (!ensureSession(error, message)) return false;

    const int port = url.port != 0 ? url.port : net::defaultPortForScheme(url.scheme);
    const bool secure = url.scheme == "https";
    const std::wstring host = utf8ToWide(url.host);

    state_->connect = SLMM_WinHttpConnect(state_->session, host.c_str(), static_cast<INTERNET_PORT>(port), 0);
    if (!state_->connect) {
        error = classifyWinHttpError(GetLastError(), false);
        message = net::httpErrorMessage(error, 0);
        return false;
    }

    std::string object = url.path.empty() ? "/" : url.path;
    if (!url.query.empty()) {
        object += '?';
        object += url.query;
    }
    const std::wstring objectWide = utf8ToWide(object);
    const std::wstring verbWide = utf8ToWide(net::httpMethodName(request.method));

    state_->request = SLMM_WinHttpOpenRequest(state_->connect, verbWide.c_str(), objectWide.c_str(), nullptr,
                                               WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               secure ? WINHTTP_FLAG_SECURE : 0);
    if (!state_->request) {
        error = classifyWinHttpError(GetLastError(), false);
        message = net::httpErrorMessage(error, 0);
        WinHttpCloseHandle(state_->connect);
        state_->connect = nullptr;
        return false;
    }

    // Редиректы разбираем сами: иначе не видно, куда сервер ведёт.
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(state_->request, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));
    // Сжатый ответ распаковывается самой системой.
    DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(state_->request, WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof(decompression));

    std::wstring headerText;
    for (const net::HttpHeader& header : request.headers) {
        if (isForbiddenHeader(header.name)) continue;
        headerText += utf8ToWide(header.name);
        headerText += L": ";
        headerText += utf8ToWide(header.value);
        headerText += L"\r\n";
    }
    if (!headerText.empty()) {
        SLMM_WinHttpAddRequestHeaders(state_->request, headerText.c_str(), static_cast<DWORD>(-1L),
                                  WINHTTP_ADDREQ_FLAG_ADD);
    }

    const std::wstring bodyWide = utf8ToWide(request.body);
    BOOL sent = FALSE;
    if (request.method == net::HttpMethod::Post && !bodyWide.empty()) {
        sent = SLMM_WinHttpSendRequest(state_->request, bodyWide.c_str(), static_cast<DWORD>(-1L), WINHTTP_NO_ADDITIONAL_HEADERS,
                                   0, 0, 0);
    } else {
        sent = SLMM_WinHttpSendRequest(state_->request, WINHTTP_NO_REQUEST_DATA, 0, WINHTTP_NO_ADDITIONAL_HEADERS, 0, 0, 0);
    }
    if (!sent) {
        error = classifyWinHttpError(GetLastError(), false);
        message = net::httpErrorMessage(error, 0);
        close();
        return false;
    }

    if (!SLMM_WinHttpReceiveResponse(state_->request, nullptr)) {
        error = classifyWinHttpError(GetLastError(), false);
        message = net::httpErrorMessage(error, 0);
        close();
        return false;
    }
    state_->tlsVersion = detectTlsVersion(state_->request);

    DWORD status = 0;
    DWORD size = sizeof(status);
    DWORD index = 0;
    if (SLMM_WinHttpQueryHeaders(state_->request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, &index)) {
        state_->status = static_cast<int>(status);
    }

    state_->headers.clear();
    DWORD rawSize = 0;
    index = 0;
    if (SLMM_WinHttpQueryHeaders(state_->request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr,
                              &rawSize, &index) &&
        rawSize > 0) {
        std::wstring raw(rawSize / sizeof(wchar_t) + 1, L'\0');
        DWORD copySize = rawSize;
        if (SLMM_WinHttpQueryHeaders(state_->request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, raw.data(),
                                 &copySize, &index)) {
            const std::string utf8 = wideToUtf8(std::wstring(raw.c_str()));
            state_->headers = net::parseHeaderBlock(utf8);
        }
    }
    return true;
}

long long WinHttpTransport::read(char* buffer, std::size_t size, HttpErrorKind& error, std::string& message) {
    if (!state_->request) {
        error = HttpErrorKind::Unknown;
        message = "соединение не открыто";
        return -1;
    }
    DWORD readBytes = 0;
    if (!WinHttpReadData(state_->request, buffer, static_cast<DWORD>(size), &readBytes)) {
        error = classifyWinHttpError(GetLastError(), true);
        message = net::httpErrorMessage(error, 0);
        return -1;
    }
    return static_cast<long long>(readBytes);
}

int WinHttpTransport::status() const { return state_->status; }

std::string WinHttpTransport::header(std::string_view name) const { return net::headerValue(state_->headers, name); }

std::vector<net::HttpHeader> WinHttpTransport::headers() const { return state_->headers; }

void WinHttpTransport::close() {
    if (state_->request) {
        WinHttpCloseHandle(state_->request);
        state_->request = nullptr;
    }
    if (state_->connect) {
        WinHttpCloseHandle(state_->connect);
        state_->connect = nullptr;
    }
}

}  // namespace platform
}  // namespace slmm
