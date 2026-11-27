#include "platform/openssl_net.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "core/proxy_config.h"
#include "net/url.h"

#if defined(__has_include)
#if __has_include(<openssl/ssl.h>)
#define SLMM_HAVE_OPENSSL 1
#endif
#endif
#ifndef SLMM_HAVE_OPENSSL
#define SLMM_HAVE_OPENSSL 0
#endif

#if SLMM_HAVE_OPENSSL

#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <wincrypt.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>
#include <openssl/x509v3.h>

namespace slmm {
namespace platform {
namespace {

using net::HttpErrorKind;
using net::HttpHeader;

// Текст ошибки без записи в kind: нужен там, где kind ещё не в области видимости.
std::string errorText(HttpErrorKind kind, std::string_view detail = {}) {
    std::string text = net::httpErrorMessage(kind, 0);
    if (!detail.empty()) {
        text += ": ";
        text += detail;
    }
    return text;
}

// Записать вид ошибки и текст. Второй параметр — именно то, что нужно делу:
// HttpClient по kind решает, повторять ли запрос.
void assignError(HttpErrorKind& target, HttpErrorKind kind, std::string& message, std::string_view detail = {}) {
    target = kind;
    message = errorText(kind, detail);
}

// Заголовки, которые транспорт собирает сам: повторно их присылать нельзя.
bool isForbiddenHeader(std::string_view name) {
    return name == "Host" || name == "Content-Length" || name == "Connection" || name == "Transfer-Encoding" ||
           name == "Accept-Encoding" || name == "Proxy-Connection" || name == "Proxy-Authorization" ||
           name == "Upgrade";
}

std::string lowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        const unsigned char byte = static_cast<unsigned char>(c);
        out.push_back(static_cast<char>(byte >= 'A' && byte <= 'Z' ? byte - 'A' + 'a' : byte));
    }
    return out;
}

std::string originForm(const net::Url& url) {
    std::string path = url.path.empty() ? std::string("/") : url.path;
    if (!url.query.empty()) {
        path += '?';
        path += url.query;
    }
    return path;
}

// Winsock поднимается один раз на процесс: пары WSAStartup/WSACleanup в
// конструкторе и деструкторе не нужны, а повторный старт из разных потоков
// не должен ронять сокеты друг друга.
bool ensureWinsock() {
    static std::once_flag once;
    static bool started = false;
    std::call_once(once, []() {
        WSADATA data{};
        started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    });
    return started;
}

void ensureOpenSsl() {
    static std::once_flag once;
    std::call_once(once, []() {
        OPENSSL_init_ssl(OPENSSL_INIT_LOAD_SSL_STRINGS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS, nullptr);
    });
}

std::string lastSslError() {
    const unsigned long code = ERR_get_error();
    if (code == 0) return {};
    char text[256] = {};
    ERR_error_string_n(code, text, sizeof text);
    return text;
}

// Сертификаты доверенных центров берутся из хранилищ Windows: так проверка
// совпадает с той, что видит браузер и WinHTTP, и не зависит от путей MSYS2.
bool addSystemCerts(X509_STORE* store, LPCWSTR name) {
    HCERTSTORE handle = CertOpenSystemStoreW(0, name);
    if (!handle) return false;
    bool added = false;
    PCCERT_CONTEXT context = nullptr;
    while ((context = CertEnumCertificatesInStore(handle, context)) != nullptr) {
        const unsigned char* bytes = context->pbCertEncoded;
        X509* cert = d2i_X509(nullptr, &bytes, static_cast<long>(context->cbCertEncoded));
        if (!cert) continue;
        if (X509_STORE_add_cert(store, cert) == 1) {
            added = true;
        } else {
            ERR_clear_error();  // уже есть — это не ошибка
        }
        X509_free(cert);
    }
    CertCloseStore(handle, 0);
    return added;
}

// Сколько сертификатов реально лежит в хранилище контекста: по этому числу
// видно, нашлись ли корневые сертификаты хоть где-то.
std::size_t storedCerts(X509_STORE* store) {
    if (!store) return 0;
    STACK_OF(X509_OBJECT)* objects = X509_STORE_get0_objects(store);
    if (!objects) return 0;
    return static_cast<std::size_t>(sk_X509_OBJECT_num(objects));
}

SSL_CTX* buildContext(std::string& message) {
    ensureOpenSsl();
    SSL_CTX* context = SSL_CTX_new(TLS_client_method());
    if (!context) {
        message = errorText(HttpErrorKind::TlsError, "SSL_CTX_new");
        return nullptr;
    }
    SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
    SSL_CTX_set_verify(context, SSL_VERIFY_PEER, nullptr);
    SSL_CTX_set_options(context, SSL_OP_NO_COMPRESSION);

    // Сначала системные хранилища Windows, затем — если их не видно (урезанная
    // среда, служба) — пути самого OpenSSL: SSL_CERT_FILE, SSL_CERT_DIR и каталог
    // из сборки. Проверка сертификата не отключается ни в одном случае.
    X509_STORE* store = SSL_CTX_get_cert_store(context);
    addSystemCerts(store, L"ROOT");
    addSystemCerts(store, L"CA");
    if (storedCerts(store) == 0) SSL_CTX_set_default_verify_paths(context);
    if (storedCerts(store) == 0) {
        SSL_CTX_free(context);
        message = errorText(HttpErrorKind::TlsError, "в системе нет корневых сертификатов");
        return nullptr;
    }
    return context;
}

std::string tlsVersionName(const SSL* ssl) {
    const char* version = SSL_get_version(ssl);
    if (!version) return {};
    if (std::strncmp(version, "TLSv", 4) == 0) return version + 4;
    return version;
}

// Соединение с таймаутом: сокет сначала неблокирующий, ожидание — через select.
SOCKET connectTcp(std::string_view host, int port, int connectTimeoutMs, int receiveTimeoutMs, HttpErrorKind& kind,
                  std::string& message) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    const std::string hostText(host);
    const std::string portText = std::to_string(port);

    addrinfo* list = nullptr;
    if (getaddrinfo(hostText.c_str(), portText.c_str(), &hints, &list) != 0 || !list) {
        assignError(kind, HttpErrorKind::DnsError, message);
        return INVALID_SOCKET;
    }

    SOCKET connected = INVALID_SOCKET;
    HttpErrorKind lastKind = HttpErrorKind::ConnectionLost;
    bool timedOut = false;
    for (addrinfo* entry = list; entry && !timedOut; entry = entry->ai_next) {
        SOCKET sock = socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        if (sock == INVALID_SOCKET) continue;

        u_long nonBlocking = 1;
        ioctlsocket(sock, FIONBIO, &nonBlocking);
        bool ready = connect(sock, entry->ai_addr, static_cast<int>(entry->ai_addrlen)) == 0;
        if (!ready && WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(sock, &writable);
            timeval wait{};
            wait.tv_sec = connectTimeoutMs / 1000;
            wait.tv_usec = (connectTimeoutMs % 1000) * 1000;
            const int selected = select(0, nullptr, &writable, nullptr, &wait);
            if (selected > 0) {
                int socketError = 0;
                int length = static_cast<int>(sizeof socketError);
                if (getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&socketError), &length) == 0 &&
                    socketError == 0) {
                    ready = true;
                }
            } else if (selected == 0) {
                timedOut = true;
                lastKind = HttpErrorKind::ConnectTimeout;
            }
        }
        if (!ready) {
            closesocket(sock);
            continue;
        }

        u_long blocking = 0;
        ioctlsocket(sock, FIONBIO, &blocking);
        const DWORD timeout = static_cast<DWORD>(receiveTimeoutMs);
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        connected = sock;
    }
    freeaddrinfo(list);

    if (connected == INVALID_SOCKET) assignError(kind, lastKind, message);
    return connected;
}

// Чтение и запись поверх уже установленного соединения: до TLS это сокет,
// после — SSL. Один код на оба случая, чтобы разбор HTTP не дублировался.
struct RawIo {
    SOCKET sock = INVALID_SOCKET;
    SSL* ssl = nullptr;

    bool send(const std::string& data, HttpErrorKind& kind, std::string& message) {
        std::size_t sent = 0;
        while (sent < data.size()) {
            const int piece = static_cast<int>(std::min<std::size_t>(data.size() - sent, 1u << 20));
            const int result = ssl ? SSL_write(ssl, data.data() + sent, piece)
                                   : ::send(sock, data.data() + sent, piece, 0);
            if (result <= 0) {
                if (ssl) {
                    const int sslError = SSL_get_error(ssl, result);
                    if (sslError == SSL_ERROR_WANT_READ || sslError == SSL_ERROR_WANT_WRITE) continue;
                    if (WSAGetLastError() == WSAETIMEDOUT) {
                        assignError(kind, HttpErrorKind::ReceiveTimeout, message);
                    } else {
                        assignError(kind, HttpErrorKind::TlsError, message, lastSslError());
                    }
                } else if (WSAGetLastError() == WSAETIMEDOUT) {
                    assignError(kind, HttpErrorKind::ReceiveTimeout, message);
                } else {
                    assignError(kind, HttpErrorKind::ConnectionLost, message);
                }
                return false;
            }
            sent += static_cast<std::size_t>(result);
        }
        return true;
    }

    // >0 — байты, 0 — конец соединения, -1 — ошибка.
    long long receive(char* buffer, std::size_t size, HttpErrorKind& kind, std::string& message) {
        for (;;) {
            const int result = ssl ? SSL_read(ssl, buffer, static_cast<int>(size))
                                   : ::recv(sock, buffer, static_cast<int>(size), 0);
            if (result > 0) return result;
            if (result == 0) return 0;
            if (ssl) {
                const int sslError = SSL_get_error(ssl, result);
                if (sslError == SSL_ERROR_WANT_READ || sslError == SSL_ERROR_WANT_WRITE) continue;
                if (sslError == SSL_ERROR_ZERO_RETURN) return 0;
                if (WSAGetLastError() == WSAETIMEDOUT) {
                    assignError(kind, HttpErrorKind::ReceiveTimeout, message);
                } else if (sslError == SSL_ERROR_SSL) {
                    assignError(kind, HttpErrorKind::TlsError, message, lastSslError());
                } else {
                    assignError(kind, HttpErrorKind::ConnectionLost, message);
                }
            } else if (WSAGetLastError() == WSAETIMEDOUT) {
                assignError(kind, HttpErrorKind::ReceiveTimeout, message);
            } else {
                assignError(kind, HttpErrorKind::ConnectionLost, message);
            }
            return -1;
        }
    }
};

// Прочитать ответ прокси до пустой строки. Тело у CONNECT не бывает.
bool readProxyHead(RawIo& io, std::string& head, HttpErrorKind& kind, std::string& message) {
    char chunk[2048];
    for (;;) {
        if (head.find("\r\n\r\n") != std::string::npos) return true;
        if (head.size() > 64 * 1024) {
            assignError(kind, HttpErrorKind::ProxyError, message, "ответ прокси слишком длинный");
            return false;
        }
        const long long got = io.receive(chunk, sizeof chunk, kind, message);
        if (got < 0) {
            kind = HttpErrorKind::ProxyError;
            return false;
        }
        if (got == 0) {
            assignError(kind, HttpErrorKind::ProxyError, message, "прокси закрыл соединение");
            return false;
        }
        head.append(chunk, static_cast<std::size_t>(got));
    }
}

int statusFromHead(const std::string& head) {
    // «HTTP/1.1 200 Connection established»
    const std::size_t space = head.find(' ');
    if (space == std::string::npos || head.size() < space + 4) return 0;
    int status = 0;
    for (std::size_t index = space + 1; index < space + 4; ++index) {
        const char c = head[index];
        if (c < '0' || c > '9') return 0;
        status = status * 10 + (c - '0');
    }
    return status;
}

bool proxyTunnel(RawIo& io, const std::string& authority, HttpErrorKind& kind, std::string& message) {
    const std::string request = "CONNECT " + authority + " HTTP/1.1\r\nHost: " + authority +
                                "\r\nProxy-Connection: keep-alive\r\n\r\n";
    if (!io.send(request, kind, message)) {
        kind = HttpErrorKind::ProxyError;
        return false;
    }
    std::string head;
    if (!readProxyHead(io, head, kind, message)) return false;
    const int status = statusFromHead(head);
    if (status < 200 || status >= 300) {
        assignError(kind, HttpErrorKind::ProxyError, message, "CONNECT ответил " + std::to_string(status));
        return false;
    }
    return true;
}

bool socks5Handshake(RawIo& io, std::string_view host, int port, HttpErrorKind& kind, std::string& message) {
    const unsigned char greeting[3] = {0x05, 0x01, 0x00};
    if (::send(io.sock, reinterpret_cast<const char*>(greeting), sizeof greeting, 0) != sizeof greeting) {
        assignError(kind, HttpErrorKind::ProxyError, message, "SOCKS5 не принял приветствие");
        return false;
    }
    unsigned char answer[2] = {};
    if (::recv(io.sock, reinterpret_cast<char*>(answer), sizeof answer, 0) != sizeof answer || answer[0] != 0x05 ||
        answer[1] != 0x00) {
        assignError(kind, HttpErrorKind::ProxyError, message, "SOCKS5 требует авторизацию или недоступен");
        return false;
    }

    std::string request;
    request.push_back(0x05);
    request.push_back(0x01);  // CONNECT
    request.push_back(0x00);
    unsigned char ipv4[4] = {};
    unsigned char ipv6[16] = {};
    const std::string hostText(host);
    if (inet_pton(AF_INET, hostText.c_str(), ipv4) == 1) {
        request.push_back(0x01);
        request.append(reinterpret_cast<const char*>(ipv4), 4);
    } else if (inet_pton(AF_INET6, hostText.c_str(), ipv6) == 1) {
        request.push_back(0x04);
        request.append(reinterpret_cast<const char*>(ipv6), 16);
    } else {
        if (hostText.size() > 255) {
            assignError(kind, HttpErrorKind::ProxyError, message, "слишком длинное имя хоста");
            return false;
        }
        request.push_back(0x03);
        request.push_back(static_cast<char>(hostText.size()));
        request += hostText;
    }
    request.push_back(static_cast<char>((port >> 8) & 0xFF));
    request.push_back(static_cast<char>(port & 0xFF));

    if (::send(io.sock, request.data(), static_cast<int>(request.size()), 0) != static_cast<int>(request.size())) {
        assignError(kind, HttpErrorKind::ProxyError, message, "SOCKS5 не принял запрос");
        return false;
    }

    unsigned char head[4] = {};
    if (::recv(io.sock, reinterpret_cast<char*>(head), sizeof head, 0) != sizeof head || head[0] != 0x05) {
        assignError(kind, HttpErrorKind::ProxyError, message, "SOCKS5 не ответил");
        return false;
    }
    if (head[1] != 0x00) {
        assignError(kind, HttpErrorKind::ProxyError, message, "SOCKS5 отказал, код " + std::to_string(head[1]));
        return false;
    }
    int skip = 0;
    if (head[3] == 0x01) {
        skip = 4 + 2;
    } else if (head[3] == 0x04) {
        skip = 16 + 2;
    } else if (head[3] == 0x03) {
        unsigned char length = 0;
        if (::recv(io.sock, reinterpret_cast<char*>(&length), 1, 0) != 1) {
            assignError(kind, HttpErrorKind::ProxyError, message, "SOCKS5 оборвал ответ");
            return false;
        }
        skip = length + 2;
    } else {
        assignError(kind, HttpErrorKind::ProxyError, message, "SOCKS5 прислал неизвестный адрес");
        return false;
    }
    char tail[260];
    int received = 0;
    while (received < skip) {
        const int got = ::recv(io.sock, tail + received, skip - received, 0);
        if (got <= 0) {
            assignError(kind, HttpErrorKind::ProxyError, message, "SOCKS5 оборвал ответ");
            return false;
        }
        received += got;
    }
    return true;
}

}  // namespace

struct OpenSslTransport::State {
    enum class Body { None, Length, Chunked, Close };

    SOCKET sock = INVALID_SOCKET;
    SSL_CTX* context = nullptr;
    SSL* ssl = nullptr;
    RawIo io;

    int status = 0;
    std::vector<HttpHeader> headers;
    std::string buffer;  // уже полученные, но ещё не отданные байты тела
    Body body = Body::None;
    std::uint64_t remaining = 0;
    bool eof = false;

    int chunkState = 0;  // 0 — строка размера, 1 — данные, 2 — хвост, 3 — конец
    std::uint64_t chunkRemaining = 0;

    std::string userAgent = "SLMM/1.0";
    std::string proxy;
    std::string proxyBypass;
    int connectTimeoutMs = 15000;
    int receiveTimeoutMs = 30000;
    std::string tlsVersion;
};

bool OpenSslTransport::available() { return true; }

OpenSslTransport::OpenSslTransport() : state_(std::make_unique<State>()) {}

OpenSslTransport::~OpenSslTransport() { close(); }

void OpenSslTransport::setTimeouts(int connectTimeoutMs, int receiveTimeoutMs) {
    state_->connectTimeoutMs = connectTimeoutMs > 0 ? connectTimeoutMs : 15000;
    state_->receiveTimeoutMs = receiveTimeoutMs > 0 ? receiveTimeoutMs : 30000;
}

void OpenSslTransport::setUserAgent(std::string userAgent) {
    if (!userAgent.empty()) state_->userAgent = std::move(userAgent);
}

void OpenSslTransport::setProxy(std::string proxy) { state_->proxy = std::move(proxy); }

void OpenSslTransport::setProxyBypass(std::string bypass) { state_->proxyBypass = std::move(bypass); }

std::string OpenSslTransport::tlsVersion() const { return state_->tlsVersion; }

void OpenSslTransport::close() {
    if (state_->ssl) {
        SSL_shutdown(state_->ssl);
        SSL_free(state_->ssl);
        state_->ssl = nullptr;
    }
    state_->io = RawIo{};
    if (state_->context) {
        SSL_CTX_free(state_->context);
        state_->context = nullptr;
    }
    if (state_->sock != INVALID_SOCKET) {
        closesocket(state_->sock);
        state_->sock = INVALID_SOCKET;
    }
    state_->status = 0;
    state_->headers.clear();
    state_->buffer.clear();
    state_->body = State::Body::None;
    state_->remaining = 0;
    state_->eof = false;
    state_->chunkState = 0;
    state_->chunkRemaining = 0;
    state_->tlsVersion.clear();
}

bool OpenSslTransport::open(const net::HttpRequest& request, HttpErrorKind& error, std::string& message) {
    close();

    net::Url url;
    if (!net::parseUrl(request.url, url) || url.opaque || url.host.empty()) {
        assignError(error, HttpErrorKind::InvalidUrl, message, "неверный адрес");
        return false;
    }
    if (url.scheme != "http" && url.scheme != "https") {
        assignError(error, HttpErrorKind::InvalidUrl, message, "поддерживаются только http и https");
        return false;
    }
    if (!ensureWinsock()) {
        assignError(error, HttpErrorKind::Unknown, message, "не удалось запустить сокеты Windows");
        return false;
    }

    const bool secure = url.scheme == "https";
    const int port = url.port != 0 ? url.port : net::defaultPortForScheme(url.scheme);

    const ProxySpec spec = parseProxy(state_->proxy);
    if (!spec.valid) {
        assignError(error, HttpErrorKind::ProxyError, message, "неверный адрес прокси: " + spec.reason);
        return false;
    }
    const bool useProxy = spec.mode != ProxyMode::Direct && !proxyBypassMatches(url.host, state_->proxyBypass);

    // Куда открывать TCP: к серверу напрямую или к прокси.
    const std::string targetHost = useProxy ? spec.host : url.host;
    const int targetPort = useProxy ? spec.port : port;
    state_->sock = connectTcp(targetHost, targetPort, state_->connectTimeoutMs, state_->receiveTimeoutMs, error, message);
    if (state_->sock == INVALID_SOCKET) return false;
    state_->io.sock = state_->sock;

    const std::string authority = net::hostForHeader(url);
    if (useProxy && spec.mode == ProxyMode::Socks5) {
        if (!socks5Handshake(state_->io, url.host, port, error, message)) {
            close();
            return false;
        }
    } else if (useProxy && secure && !proxyTunnel(state_->io, authority, error, message)) {
        close();
        return false;
    }

    if (secure) {
        state_->context = buildContext(message);
        if (!state_->context) {
            close();
            error = HttpErrorKind::TlsError;
            return false;
        }
        SSL* ssl = SSL_new(state_->context);
        if (!ssl) {
            assignError(error, HttpErrorKind::TlsError, message, "SSL_new");
            close();
            return false;
        }
        SSL_set_tlsext_host_name(ssl, url.host.c_str());
        SSL_set1_host(ssl, url.host.c_str());
        X509_VERIFY_PARAM_set_hostflags(SSL_get0_param(ssl), X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
        SSL_set_fd(ssl, static_cast<int>(state_->sock));
        if (SSL_connect(ssl) != 1) {
            const std::string detail = lastSslError();
            assignError(error, HttpErrorKind::TlsError, message,
                        detail.empty() ? "рукопожатие не удалось" : detail);
            SSL_free(ssl);
            close();
            return false;
        }
        state_->ssl = ssl;
        state_->io.ssl = ssl;
        state_->tlsVersion = tlsVersionName(ssl);
    }

    // Адрес в строке запроса: через HTTP-прокси для http — полный, иначе путь.
    std::string target = originForm(url);
    if (useProxy && spec.mode == ProxyMode::Http && !secure) target = url.scheme + "://" + authority + target;

    std::string head = std::string(net::httpMethodName(request.method)) + " " + target + " HTTP/1.1\r\n";
    head += "Host: " + authority + "\r\n";
    head += "Connection: close\r\n";
    head += "Accept-Encoding: identity\r\n";
    for (const HttpHeader& header : request.headers) {
        if (isForbiddenHeader(header.name)) continue;
        head += header.name;
        head += ": ";
        head += header.value;
        head += "\r\n";
    }
    if (request.method == net::HttpMethod::Post && !request.body.empty()) {
        head += "Content-Length: " + std::to_string(request.body.size()) + "\r\n";
    }
    head += "\r\n";
    if (request.method == net::HttpMethod::Post) head += request.body;

    if (!state_->io.send(head, error, message)) {
        close();
        return false;
    }

    // Заголовки ответа: до пустой строки, промежуточные 1xx пропускаются.
    std::string raw;
    char chunk[8192];
    for (;;) {
        const std::size_t end = raw.find("\r\n\r\n");
        if (end != std::string::npos) {
            const int status = statusFromHead(raw);
            if (status >= 100 && status < 200) {
                // 100 Continue и подобные: дальше идёт настоящий ответ.
                raw.erase(0, end + 4);
                continue;
            }
            state_->status = status;
            state_->headers = net::parseHeaderBlock(raw.substr(0, end));
            state_->buffer.assign(raw, end + 4, std::string::npos);
            break;
        }
        if (raw.size() > 128 * 1024) {
            assignError(error, HttpErrorKind::ServerError, message, "слишком длинные заголовки ответа");
            close();
            return false;
        }
        const long long got = state_->io.receive(chunk, sizeof chunk, error, message);
        if (got < 0) {
            close();
            return false;
        }
        if (got == 0) {
            assignError(error, HttpErrorKind::ConnectionLost, message, "сервер закрыл соединение до ответа");
            close();
            return false;
        }
        raw.append(chunk, static_cast<std::size_t>(got));
    }

    // Тело: длина, chunked или до закрытия соединения.
    const int status = state_->status;
    const bool bodyless = request.method == net::HttpMethod::Head || status == 204 || status == 304 ||
                          (status >= 100 && status < 200);
    if (bodyless) {
        state_->body = State::Body::None;
    } else {
        const std::string encoding = lowerAscii(net::headerValue(state_->headers, "Transfer-Encoding"));
        const std::string length = net::headerValue(state_->headers, "Content-Length");
        if (encoding.find("chunked") != std::string::npos) {
            state_->body = State::Body::Chunked;
        } else if (!length.empty()) {
            state_->body = State::Body::Length;
            state_->remaining = std::strtoull(length.c_str(), nullptr, 10);
        } else {
            state_->body = State::Body::Close;
        }
    }
    return true;
}

long long OpenSslTransport::read(char* buffer, std::size_t size, HttpErrorKind& error, std::string& message) {
    if (state_->sock == INVALID_SOCKET) {
        assignError(error, HttpErrorKind::Unknown, message, "соединение не открыто");
        return -1;
    }
    if (size == 0) return 0;

    const auto takeFromBuffer = [this](char* out, std::size_t want) {
        const std::size_t take = std::min(want, state_->buffer.size());
        if (take > 0) {
            std::memcpy(out, state_->buffer.data(), take);
            state_->buffer.erase(0, take);
        }
        return take;
    };
    const auto fill = [this, &error, &message]() {
        char chunk[16 * 1024];
        const long long got = state_->io.receive(chunk, sizeof chunk, error, message);
        if (got < 0) return false;
        if (got == 0) {
            state_->eof = true;
            return true;
        }
        state_->buffer.append(chunk, static_cast<std::size_t>(got));
        return true;
    };

    switch (state_->body) {
        case State::Body::None: return 0;

        case State::Body::Length: {
            while (state_->buffer.empty() && state_->remaining > 0) {
                if (!fill()) return -1;
                if (state_->eof) {
                    assignError(error, HttpErrorKind::ConnectionLost, message, "ответ короче Content-Length");
                    return -1;
                }
            }
            if (state_->remaining == 0) return 0;
            const std::size_t want = static_cast<std::size_t>(
                std::min<std::uint64_t>(std::min<std::uint64_t>(size, state_->remaining), state_->buffer.size()));
            const std::size_t got = takeFromBuffer(buffer, want);
            state_->remaining -= got;
            return static_cast<long long>(got);
        }

        case State::Body::Close: {
            if (state_->buffer.empty()) {
                if (!fill()) return -1;
                if (state_->eof) return 0;
            }
            return static_cast<long long>(takeFromBuffer(buffer, size));
        }

        case State::Body::Chunked: {
            for (;;) {
                if (state_->chunkState == 1) {
                    if (state_->chunkRemaining > 0) {
                        if (state_->buffer.empty()) {
                            if (!fill()) return -1;
                            if (state_->eof) {
                                assignError(error, HttpErrorKind::ConnectionLost, message, "обрыв chunked-ответа");
                                return -1;
                            }
                            continue;
                        }
                        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(
                            std::min<std::uint64_t>(size, state_->chunkRemaining), state_->buffer.size()));
                        const std::size_t got = takeFromBuffer(buffer, want);
                        state_->chunkRemaining -= got;
                        return static_cast<long long>(got);
                    }
                    // После данных идёт CRLF.
                    while (state_->buffer.size() < 2) {
                        if (!fill()) return -1;
                        if (state_->eof) {
                            assignError(error, HttpErrorKind::ConnectionLost, message, "обрыв chunked-ответа");
                            return -1;
                        }
                    }
                    if (state_->buffer.compare(0, 2, "\r\n") != 0) {
                        assignError(error, HttpErrorKind::ServerError, message, "неверный chunked-ответ");
                        return -1;
                    }
                    state_->buffer.erase(0, 2);
                    state_->chunkState = 0;
                    continue;
                }
                if (state_->chunkState == 0) {
                    const std::size_t lineEnd = state_->buffer.find("\r\n");
                    if (lineEnd == std::string::npos) {
                        if (state_->buffer.size() > 4096) {
                            assignError(error, HttpErrorKind::ServerError, message,
                                        "слишком длинная строка размера chunk");
                            return -1;
                        }
                        if (!fill()) return -1;
                        if (state_->eof) {
                            assignError(error, HttpErrorKind::ConnectionLost, message, "обрыв chunked-ответа");
                            return -1;
                        }
                        continue;
                    }
                    std::string sizeText = state_->buffer.substr(0, lineEnd);
                    state_->buffer.erase(0, lineEnd + 2);
                    const std::size_t semicolon = sizeText.find(';');
                    if (semicolon != std::string::npos) sizeText.resize(semicolon);
                    std::uint64_t chunkSize = 0;
                    bool valid = !sizeText.empty();
                    for (const char c : sizeText) {
                        int digit = -1;
                        if (c >= '0' && c <= '9') digit = c - '0';
                        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
                        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
                        if (digit < 0) {
                            valid = false;
                            break;
                        }
                        chunkSize = chunkSize * 16 + static_cast<std::uint64_t>(digit);
                    }
                    if (!valid) {
                        assignError(error, HttpErrorKind::ServerError, message, "неверный размер chunk");
                        return -1;
                    }
                    if (chunkSize == 0) {
                        state_->chunkState = 2;
                    } else {
                        state_->chunkState = 1;
                        state_->chunkRemaining = chunkSize;
                    }
                    continue;
                }
                if (state_->chunkState == 2) {
                    // Хвост после нулевого chunk: до пустой строки.
                    if (state_->buffer.size() >= 2 && state_->buffer.compare(0, 2, "\r\n") == 0) {
                        state_->buffer.erase(0, 2);
                        state_->chunkState = 3;
                        return 0;
                    }
                    const std::size_t tailEnd = state_->buffer.find("\r\n\r\n");
                    if (tailEnd != std::string::npos) {
                        state_->buffer.erase(0, tailEnd + 4);
                        state_->chunkState = 3;
                        return 0;
                    }
                    if (!fill()) return -1;
                    if (state_->eof) {
                        state_->chunkState = 3;
                        return 0;
                    }
                    continue;
                }
                return 0;  // chunkState == 3
            }
        }
    }
    return 0;
}

int OpenSslTransport::status() const { return state_->status; }

std::string OpenSslTransport::header(std::string_view name) const {
    return net::headerValue(state_->headers, name);
}

std::vector<HttpHeader> OpenSslTransport::headers() const { return state_->headers; }

}  // namespace platform
}  // namespace slmm

#else  // !SLMM_HAVE_OPENSSL

namespace slmm {
namespace platform {

struct OpenSslTransport::State {};

bool OpenSslTransport::available() { return false; }

OpenSslTransport::OpenSslTransport() : state_(std::make_unique<State>()) {}

OpenSslTransport::~OpenSslTransport() = default;

void OpenSslTransport::setTimeouts(int, int) {}
void OpenSslTransport::setUserAgent(std::string) {}
void OpenSslTransport::setProxy(std::string) {}
void OpenSslTransport::setProxyBypass(std::string) {}
std::string OpenSslTransport::tlsVersion() const { return {}; }

bool OpenSslTransport::open(const net::HttpRequest&, net::HttpErrorKind& error, std::string& message) {
    error = net::HttpErrorKind::TlsError;
    message = "SLMM собран без OpenSSL: запасной транспорт недоступен";
    return false;
}

long long OpenSslTransport::read(char*, std::size_t, net::HttpErrorKind& error, std::string& message) {
    error = net::HttpErrorKind::TlsError;
    message = "SLMM собран без OpenSSL: запасной транспорт недоступен";
    return -1;
}

int OpenSslTransport::status() const { return 0; }
std::string OpenSslTransport::header(std::string_view) const { return {}; }
std::vector<net::HttpHeader> OpenSslTransport::headers() const { return {}; }
void OpenSslTransport::close() {}

}  // namespace platform
}  // namespace slmm

#endif  // SLMM_HAVE_OPENSSL
