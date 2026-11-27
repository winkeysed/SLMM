#pragma once

// Транспорт WinHTTP: единственное место, где SLMM ходит в сеть. Объявление
// не тянет windows.h — реализация прячется за указателем, поэтому сетевой слой
// можно подключать откуда угодно.

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "net/http_client.h"

namespace slmm {
namespace platform {

class WinHttpTransport : public net::IHttpTransport {
public:
    WinHttpTransport();
    ~WinHttpTransport() override;

    WinHttpTransport(const WinHttpTransport&) = delete;
    WinHttpTransport& operator=(const WinHttpTransport&) = delete;

    // Таймауты в миллисекундах и имя агента: то, что клиент прислал в настройках.
    void setTimeouts(int connectTimeoutMs, int receiveTimeoutMs);
    void setUserAgent(std::string userAgent);
    // Прокси для WinHTTP: «http://host:port» или «socks5://host:port».
    // Пустая строка — соединение напрямую.
    void setProxy(std::string proxy);
    // Список адресов, которые идут мимо прокси: «127.0.0.1;localhost».
    void setProxyBypass(std::string bypass);

    // Версия TLS последнего успешного запроса («1.2», «1.3»), пустая строка —
    // соединение было без TLS или определить версию не удалось.
    std::string tlsVersion() const;

    bool open(const net::HttpRequest& request, net::HttpErrorKind& error, std::string& message) override;
    long long read(char* buffer, std::size_t size, net::HttpErrorKind& error, std::string& message) override;
    int status() const override;
    std::string header(std::string_view name) const override;
    std::vector<net::HttpHeader> headers() const override;
    void close() override;

private:
    struct State;
    // Сессия WinHTTP и прокси: создаются один раз и живут до конца работы.
    bool ensureSession(net::HttpErrorKind& error, std::string& message);
    std::unique_ptr<State> state_;
};

}  // namespace platform
}  // namespace slmm
