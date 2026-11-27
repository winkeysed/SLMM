#pragma once

// Настройки сети: прокси, таймауты, повторы, кэш. Чистая логика без windows.h:
// значения лежат в секции «net» файла настроек, а применяет их сетевой слой.

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>

#include "core/json.h"

namespace slmm {

// Всё, что касается сети и переживает перезапуск.
struct NetConfig {
    std::string proxy;         // "" — напрямую; "http://host:port"; "socks5://host:port"
    std::string proxyBypass;   // "127.0.0.1;localhost" — адреса мимо прокси
    int connectTimeoutMs = 15000;
    int receiveTimeoutMs = 30000;
    int requestBudgetMs = 120000;  // общий бюджет запроса, 0 — без ограничения
    int retries = 3;                // повторов после первой попытки
    std::string userAgent = "SLMM/1.0";
    std::string cacheDir;           // "" — папка кэша по умолчанию
    int cacheLimitMb = 0;           // 0 — без лимита
};

namespace detail {

// Свои помощники вместо общих из config.h: файл должен быть самодостаточным.
inline std::string netJsonString(const JsonValue& object, std::string_view key, std::string fallback) {
    const JsonValue* value = object.find(key);
    if (!value || value->type != JsonType::String) return fallback;
    return value->text;
}

inline int netJsonInt(const JsonValue& object, std::string_view key, int fallback) {
    const JsonValue* value = object.find(key);
    if (!value || value->type != JsonType::Number) return fallback;
    return static_cast<int>(std::llround(std::clamp(value->number, -1.0e9, 1.0e9)));
}

// Читает секцию «net». Отсутствующая или битая секция — значения по умолчанию.
inline NetConfig readNetConfig(const JsonValue& root) {
    NetConfig net;
    const JsonValue* section = root.find("net");
    if (!section || section->type != JsonType::Object) return net;

    net.proxy = netJsonString(*section, "proxy", net.proxy);
    net.proxyBypass = netJsonString(*section, "proxyBypass", net.proxyBypass);
    net.connectTimeoutMs = std::clamp(netJsonInt(*section, "connectTimeoutMs", net.connectTimeoutMs), 1000, 300000);
    net.receiveTimeoutMs = std::clamp(netJsonInt(*section, "receiveTimeoutMs", net.receiveTimeoutMs), 1000, 300000);
    net.requestBudgetMs = std::clamp(netJsonInt(*section, "requestBudgetMs", net.requestBudgetMs), 0, 600000);
    net.retries = std::clamp(netJsonInt(*section, "retries", net.retries), 0, 10);
    net.userAgent = netJsonString(*section, "userAgent", net.userAgent);
    net.cacheDir = netJsonString(*section, "cacheDir", net.cacheDir);
    net.cacheLimitMb = std::max(0, netJsonInt(*section, "cacheLimitMb", net.cacheLimitMb));
    return net;
}

// Пишет секцию «net» в файл настроек.
inline JsonValue writeNetConfig(const NetConfig& net) {
    JsonValue section = JsonValue::makeObject();
    section.set("proxy", JsonValue::makeString(net.proxy));
    section.set("proxyBypass", JsonValue::makeString(net.proxyBypass));
    section.set("connectTimeoutMs", JsonValue::makeNumber(net.connectTimeoutMs));
    section.set("receiveTimeoutMs", JsonValue::makeNumber(net.receiveTimeoutMs));
    section.set("requestBudgetMs", JsonValue::makeNumber(net.requestBudgetMs));
    section.set("retries", JsonValue::makeNumber(net.retries));
    section.set("userAgent", JsonValue::makeString(net.userAgent));
    section.set("cacheDir", JsonValue::makeString(net.cacheDir));
    section.set("cacheLimitMb", JsonValue::makeNumber(net.cacheLimitMb));
    return section;
}

}  // namespace detail
}  // namespace slmm
