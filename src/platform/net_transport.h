#pragma once

// Транспорт приложения: WinHTTP как основной и OpenSSL как запасной. Если
// системный TLS (Schannel) сломан, WinHTTP на первом же https-запросе отдаёт
// ошибку TLS — FallbackTransport запоминает это и переводит все следующие
// запросы на OpenSSL, поэтому пользователь не видит «ошибка сети».
//
// Модуль отдельный от win_net/openssl_net, чтобы правило «настоящая сеть
// только в platform» продолжало работать, а логика выбора была проверяема
// офлайн: FallbackTransport принимает любые два IHttpTransport, в тестах —
// подставные.

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "net/http_client.h"
#include "platform/openssl_net.h"
#include "platform/win_net.h"

namespace slmm {
namespace platform {

// Ошибка TLS или неопознанный сбой WinHTTP — достаточный повод попробовать
// OpenSSL. Сетевые ошибки (DNS, таймаут, обрыв) в запасной путь не ведут:
// там OpenSSL ответит тем же, только медленнее.
bool shouldFallBack(net::HttpErrorKind error);

// Первый запрос идёт в primary, а если тот не смог установить защищённое
// соединение — в backup. После удачного перехода backup становится основным
// до конца работы транспорта.
class FallbackTransport : public net::IHttpTransport {
public:
    FallbackTransport(net::IHttpTransport& primary, net::IHttpTransport* backup = nullptr);
    ~FallbackTransport() override = default;

    FallbackTransport(const FallbackTransport&) = delete;
    FallbackTransport& operator=(const FallbackTransport&) = delete;

    bool backupActive() const { return backupActive_; }
    // Сколько раз случался переход: нужен только тестам и журналу.
    int switches() const { return switches_; }
    // Принудительный выбор backend (SOCKS5 и ручная настройка). false
    // возвращает WinHTTP: следующая ошибка TLS снова включит OpenSSL.
    void useBackup(bool active);

    bool open(const net::HttpRequest& request, net::HttpErrorKind& error, std::string& message) override;
    long long read(char* buffer, std::size_t size, net::HttpErrorKind& error, std::string& message) override;
    int status() const override;
    std::string header(std::string_view name) const override;
    std::vector<net::HttpHeader> headers() const override;
    void close() override;

private:
    net::IHttpTransport& primary_;
    net::IHttpTransport* backup_ = nullptr;
    bool backupActive_ = false;
    int switches_ = 0;
};

// Готовый транспорт для приложения: оба backend живут внутри, настройки
// применяются к обоим, а выбранный backend виден диагностике.
class DefaultTransport : public net::IHttpTransport {
public:
    DefaultTransport();
    ~DefaultTransport() override = default;

    DefaultTransport(const DefaultTransport&) = delete;
    DefaultTransport& operator=(const DefaultTransport&) = delete;

    void setTimeouts(int connectTimeoutMs, int receiveTimeoutMs);
    void setUserAgent(std::string userAgent);
    // SOCKS5 уходит сразу в OpenSSL: WinHTTP такую схему не умеет и вернул бы
    // «прокси не отвечает», хотя прокси рабочий.
    void setProxy(std::string proxy);
    void setProxyBypass(std::string bypass);

    // Версия TLS последнего запроса: у WinHTTP «1.3», у OpenSSL приводится к
    // тому же виду.
    std::string tlsVersion() const;
    // «WinHTTP» или «OpenSSL» — что реально отвечает за сеть.
    std::string backendName() const;
    bool usingOpenSsl() const;
    bool opensslAvailable() const { return OpenSslTransport::available(); }

    bool open(const net::HttpRequest& request, net::HttpErrorKind& error, std::string& message) override;
    long long read(char* buffer, std::size_t size, net::HttpErrorKind& error, std::string& message) override;
    int status() const override;
    std::string header(std::string_view name) const override;
    std::vector<net::HttpHeader> headers() const override;
    void close() override;

private:
    WinHttpTransport winhttp_;
    OpenSslTransport openssl_;
    FallbackTransport route_;
    bool preferOpenSsl_ = false;  // SOCKS5 или ручной выбор backend
};

}  // namespace platform
}  // namespace slmm
