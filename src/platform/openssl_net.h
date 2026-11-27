#pragma once

// Запасной транспорт HTTPS: Winsock + OpenSSL. Нужен там, где системный
// Schannel сломан (например, в реестре нет настроек TLS): WinHTTP тогда
// отвечает «ошибка сети» на любой https-запрос, а OpenSSL держит свой список
// шифров и проверяет сертификаты по системному хранилищу Windows.
//
// Прокси понимает http:// (CONNECT для https) и socks5:// — в отличие от
// WinHTTP, который SOCKS5 не умеет. Редиректы, ретраи, прогресс и отмену
// разбирает HttpClient: транспорт отдаёт статус, заголовки и поток тела.
//
// Модуль собирается только при наличии <openssl/ssl.h> (проверка через
// __has_include). Без заголовков класс остаётся, но available() = false.

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "net/http_client.h"

namespace slmm {
namespace platform {

class OpenSslTransport : public net::IHttpTransport {
public:
    // Собран ли транспорт с OpenSSL. Если false, open() сразу возвращает
    // ошибку TLS, и вызывающий код остаётся на WinHTTP.
    static bool available();

    OpenSslTransport();
    ~OpenSslTransport() override;

    OpenSslTransport(const OpenSslTransport&) = delete;
    OpenSslTransport& operator=(const OpenSslTransport&) = delete;

    void setTimeouts(int connectTimeoutMs, int receiveTimeoutMs);
    void setUserAgent(std::string userAgent);
    // «http://host:port», «socks5://host:port» или пустая строка — напрямую.
    void setProxy(std::string proxy);
    // Адреса, которые идут мимо прокси: «127.0.0.1;localhost;192.168.*».
    void setProxyBypass(std::string bypass);

    // Версия TLS последнего успешного запроса («1.3», «1.2»).
    std::string tlsVersion() const;

    bool open(const net::HttpRequest& request, net::HttpErrorKind& error, std::string& message) override;
    long long read(char* buffer, std::size_t size, net::HttpErrorKind& error, std::string& message) override;
    int status() const override;
    std::string header(std::string_view name) const override;
    std::vector<net::HttpHeader> headers() const override;
    void close() override;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace platform
}  // namespace slmm
