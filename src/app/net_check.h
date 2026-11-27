#pragma once

// Диагностика сети для `slmm --net-check`. Слой app связывает настройки,
// сетевой клиент и транспорт (WinHTTP с запасным OpenSSL); результат уходит
// и в консоль, и в журнал.

#include <string>

#include "core/net_config.h"

namespace slmm {

struct NetCheckEntry {
    bool ok = false;
    int status = 0;              // HTTP-код, 0 — запрос не ушёл
    long long latencyMs = 0;
    std::string error;
};

struct NetCheckResult {
    NetCheckEntry directDeezer;
    NetCheckEntry directSoundCloud;
    NetCheckEntry proxyDeezer;
    NetCheckEntry proxySoundCloud;
    NetCheckEntry externalIp;
    bool proxyConfigured = false;
    bool proxyAvailable = false;  // SOCKS5 разбирается, но WinHTTP его не умеет
    std::string proxyLabel;
    std::string externalIpAddress;
    std::string tlsDirect;
    std::string tlsProxy;
    // Чем реально шла проверка: «WinHTTP» или «OpenSSL». Пустая строка —
    // запросы не ушли вовсе.
    std::string backend;
};

// Запросы уходят с таймаутами из настроек, но без ретраев: диагностика должна
// отвечать быстро. Ошибки отдельных адресов попадают в result, а не в error.
bool runNetCheck(const NetConfig& config, NetCheckResult& result, std::string& error);

// Человеческий отчёт: прямо / через прокси, задержка, IP, версия TLS.
std::string formatNetCheck(const NetCheckResult& result);

}  // namespace slmm
