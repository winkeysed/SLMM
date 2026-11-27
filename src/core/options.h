#pragma once

// Аргументы командной строки. Функция не знает про argv: принимает список строк,
// поэтому разбор проверяется юнит-тестами без запуска процесса.

#include <cstddef>
#include <string>
#include <vector>

#include "core/proxy_config.h"

namespace slmm {

// ---------------------------------------------------------------------------
// Аргументы командной строки
// ---------------------------------------------------------------------------

struct Options {
    std::string audio;
    std::string art;
    std::string lyrics;
    std::string config;
    std::string theme;    // тема оформления на этот запуск
    bool demo = false;
    bool help = false;
    bool themes = false;  // список встроенных тем
    bool fresh = false;   // начать с начала, сохранённую позицию не применять
    bool noSave = false;  // не записывать состояние в конфигурацию
    bool netCheck = false;  // проверить сеть и выйти
    bool proxySet = false;  // прокси задан в командной строке
    bool warpProxy = false;  // пресета WARP Local proxy
    int warpPort = kWarpProxyPort;
    std::string proxy;  // адрес прокси, если задан вручную
};

inline bool parseOptions(const std::vector<std::string>& args, Options& options, std::string& error) {
    for (std::size_t index = 0; index < args.size(); ++index) {
        const std::string& argument = args[index];
        if (argument == "--demo") {
            options.demo = true;
        } else if (argument == "--themes") {
            options.themes = true;
        } else if (argument == "--fresh") {
            options.fresh = true;
        } else if (argument == "--no-save") {
            options.noSave = true;
        } else if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else if (argument == "--net-check") {
            options.netCheck = true;
        } else if (argument == "--warp-proxy") {
            // Одна кнопка: подставить готовый адрес WARP Local proxy.
            options.warpProxy = true;
            options.proxy = warpLocalProxy(options.warpPort);
            options.proxySet = true;
        } else if (argument == "--warp-port") {
            if (index + 1 >= args.size()) {
                error = "После --warp-port нужен номер порта";
                return false;
            }
            const std::string& value = args[++index];
            long long port = 0;
            bool digits = !value.empty();
            for (const char c : value) {
                if (c < '0' || c > '9') {
                    digits = false;
                    break;
                }
                port = port * 10 + (c - '0');
                if (port > 65535) {
                    digits = false;
                    break;
                }
            }
            if (!digits || port <= 0) {
                error = "Неверный порт: " + value;
                return false;
            }
            options.warpPort = static_cast<int>(port);
            if (options.warpProxy) {
                options.proxy = warpLocalProxy(port);
                options.proxySet = true;
            }
        } else if (argument.rfind("--proxy=", 0) == 0) {
            // Форма с '=' позволяет задать пустую строку даже там, где
            // командная оболочка съедает пустой аргумент.
            options.proxy = argument.substr(std::string("--proxy=").size());
            options.proxySet = true;
            options.warpProxy = false;
        } else if (argument == "--proxy") {
            if (index + 1 >= args.size()) {
                error = "После --proxy нужен адрес (или пустая строка для прямого соединения)";
                return false;
            }
            options.proxy = args[++index];
            options.proxySet = true;
            options.warpProxy = false;
        } else if (argument == "--art" || argument == "--lyrics" || argument == "--config" || argument == "--theme") {
            if (index + 1 >= args.size()) {
                error = "После " + argument + " нужен путь к файлу";
                return false;
            }
            const std::string& value = args[++index];
            if (argument == "--art") options.art = value;
            else if (argument == "--lyrics") options.lyrics = value;
            else if (argument == "--theme") options.theme = value;
            else options.config = value;
        } else if (!argument.empty() && argument[0] == '-') {
            error = "Неизвестный аргумент: " + argument;
            return false;
        } else if (options.audio.empty()) {
            options.audio = argument;
        } else {
            error = "Указано несколько аудиофайлов";
            return false;
        }
    }
    return true;
}

}  // namespace slmm
