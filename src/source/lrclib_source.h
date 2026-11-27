#pragma once

// Источник текстов LRCLIB. Сеть идёт через внедрённый HttpClient, файлы — через
// стандартную библиотеку, поэтому слой не тянет windows.h и проверяется офлайн.
//
// Порядок: LRC рядом с аудио -> локальный кэш -> сеть. На один трек за сеанс
// уходит не больше одного сетевого запроса; 429 и «ничего не найдено» — тихий
// отказ без текста ошибки, чтобы интерфейс не мигал красным.

#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "net/http_client.h"
#include "source/lrclib_api.h"

namespace slmm {
namespace source {

class LrcLibSource {
public:
    explicit LrcLibSource(net::HttpClient& http, std::string baseUrl = std::string(kLrcLibBaseUrl))
        : http_(http), baseUrl_(std::move(baseUrl)) {}

    bool enabled() const { return enabled_; }
    void setEnabled(bool value) { enabled_ = value; }

    const std::filesystem::path& cacheDir() const { return cacheDir_; }
    void setCacheDir(std::filesystem::path dir) { cacheDir_ = std::move(dir); }

    // Сеть: сначала точный /api/get, при 404 — /api/search и лучшее совпадение.
    // error пустой, если текста просто нет или сервер ответил 429.
    bool fetch(const LrcLibQuery& query, LrcLibRecord& out, std::string& error);

    // Полный путь с кэшем. audio может быть пустым (Spotify): тогда текст
    // кладётся только в кэш. savedPath — куда в итоге записан LRC.
    bool ensureLyrics(const LrcLibQuery& query, const std::filesystem::path& audio,
                      std::filesystem::path& savedPath, std::string& error);

    // Сбрасывает память о запрошенных треках — нужен тестам и повтору по
    // явной команде пользователя (S8: клавиша Y).
    void forgetRequests() { requested_.clear(); }

private:
    bool requestGet(const LrcLibQuery& query, LrcLibRecord& out, int& status, std::string& error);
    bool requestSearch(const LrcLibQuery& query, LrcLibRecord& out, int& status, std::string& error);

    net::HttpClient& http_;
    std::string baseUrl_;
    std::filesystem::path cacheDir_;
    bool enabled_ = true;
    std::set<std::string> requested_;
};

}  // namespace source
}  // namespace slmm
