#include "source/lrclib_source.h"

#include <fstream>
#include <system_error>
#include <utility>

namespace slmm {
namespace source {
namespace {

bool readTextFile(const std::filesystem::path& path, std::string& out) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    out.assign((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return input.good() || input.eof();
}

bool writeTextFile(const std::filesystem::path& path, std::string_view text) {
    std::error_code code;
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    return output.good();
}

net::HttpOptions jsonOptions() {
    net::HttpOptions options;
    options.headers.push_back(net::HttpHeader{"Accept", "application/json"});
    // LRCLIB просит представляться в User-Agent; общий агент сети уже стоит,
    // здесь добавляем только понятную пометку клиента.
    options.headers.push_back(net::HttpHeader{"Lrclib-Client", "SLMM/1.0"});
    return options;
}

}  // namespace

bool LrcLibSource::requestGet(const LrcLibQuery& query, LrcLibRecord& out, int& status, std::string& error) {
    net::HttpResponse response;
    const bool ok = http_.get(lrcLibGetUrl(query, baseUrl_), response, jsonOptions(), &error);
    status = response.status;
    if (!ok) return false;
    if (!parseLrcLibGetResponse(response.body, out, error)) return false;
    return out.hasLyrics();
}

bool LrcLibSource::requestSearch(const LrcLibQuery& query, LrcLibRecord& out, int& status, std::string& error) {
    net::HttpResponse response;
    const bool ok = http_.get(lrcLibSearchUrl(query, baseUrl_), response, jsonOptions(), &error);
    status = response.status;
    if (!ok) return false;

    std::vector<LrcLibRecord> records;
    if (!parseLrcLibSearchResponse(response.body, records, error)) return false;
    const int best = bestLrcLibMatch(records, query);
    if (best < 0) return false;  // пустой ответ или ничего похожего — не ошибка
    out = records[static_cast<std::size_t>(best)];
    return out.hasLyrics();
}

bool LrcLibSource::fetch(const LrcLibQuery& query, LrcLibRecord& out, std::string& error) {
    error.clear();
    if (!enabled_) return false;
    if (query.track.empty()) return false;

    // Один запрос на трек за сеанс: повторные вызовы из интерфейса не должны
    // долбить сервер, даже если текста нет.
    const std::string key = lrcLibCacheKey(query);
    if (!requested_.insert(key).second) return false;

    int status = 0;
    if (requestGet(query, out, status, error)) return true;

    // 429 — тихий отказ: лимит не повод показывать ошибку.
    if (status == 429) {
        error.clear();
        return false;
    }
    // Сетевая ошибка (status 0) — дальше идти незачем, поиск упадёт так же.
    if (status == 0) return false;
    // Прочий HTTP-отказ точного запроса: пробуем поиск. 404 — обычное «нет текста».
    error.clear();

    if (requestSearch(query, out, status, error)) return true;
    if (status == 429 || status == 404) error.clear();
    return false;
}

bool LrcLibSource::ensureLyrics(const LrcLibQuery& query, const std::filesystem::path& audio,
                                std::filesystem::path& savedPath, std::string& error) {
    savedPath.clear();
    error.clear();
    if (!enabled_) return false;

    // 1. Готовый LRC рядом с аудио: его мог положить редактор или прошлый запуск.
    const std::filesystem::path sidecar = lrcLibSidecarPath(audio);
    std::string text;
    if (!sidecar.empty() && readTextFile(sidecar, text) && !text.empty()) {
        savedPath = sidecar;
        return true;
    }

    // 2. Локальный кэш текстов. Для внешнего трека (Spotify) он и есть хранилище.
    const std::filesystem::path cached =
        cacheDir_.empty() ? std::filesystem::path{} : cacheDir_ / lrcLibCacheFileName(query);
    if (!cached.empty() && readTextFile(cached, text) && !text.empty()) {
        if (!sidecar.empty() && writeTextFile(sidecar, text)) {
            savedPath = sidecar;
        } else {
            savedPath = cached;
        }
        return true;
    }

    // 3. Сеть.
    LrcLibRecord record;
    if (!fetch(query, record, error)) return false;

    text = lrcLibLyrics(record, query.durationMs);
    if (text.empty()) return false;

    if (!cached.empty()) writeTextFile(cached, text);
    if (!sidecar.empty() && writeTextFile(sidecar, text)) {
        savedPath = sidecar;
    } else if (!cached.empty()) {
        savedPath = cached;
    }
    return !savedPath.empty();
}

}  // namespace source
}  // namespace slmm
