#pragma once

// Прямая ссылка на аудиопоток SoundCloud без платного API-ключа: публичный
// client_id берётся из веб-версии (HTML -> JS-бандлы -> client_id), а не из
// настроек. Сеть идёт через общий HttpClient, поэтому весь модуль проверяется
// офлайн на подставном транспорте (tests/test_source.cpp), как и остальные
// источники.
//
// Пример:
//
//   platform::WinHttpTransport transport;
//   net::HttpClient http(transport, settings);
//   source::SoundCloudResolverOptions options;
//   options.proxy = "http://127.0.0.1:40000";
//   options.applyProxy = [&transport](const std::string& proxy) { transport.setProxy(proxy); };
//   source::SoundCloudResolver resolver(http, options);
//
//   auto future = resolver.resolveStreamUrlAsync("https://soundcloud.com/artist/track");
//   source::ScStreamResult stream = future.get();
//   if (stream.ok) {
//       // AudioPlayer::open ждёт файл: поток сначала скачивается в кэш.
//       std::filesystem::path cache = cacheDir / "track.mp3";
//       if (http.download(stream.url, cache)) player.open(cache);
//   }
//
// resolver должен жить дольше future: фоновая задача держит указатель на него.

#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "net/http_client.h"

namespace slmm {
namespace source {

// Один транскодинг из media.transcodings.
struct ScTranscoding {
    std::string url;
    std::string protocol;  // progressive — прямой файл, hls — плейлист .m3u8
    std::string mimeType;  // audio/mpeg, audio/mp4, audio/ogg
};

// Результат resolveStreamUrl: ссылка и её протокол либо причина отказа.
struct ScStreamResult {
    bool ok = false;
    std::string url;
    std::string protocol;
    std::string mimeType;
    std::string error;
};

struct SoundCloudResolverOptions {
    std::string pageUrl = "https://soundcloud.com";
    std::string apiBase = "https://api-v2.soundcloud.com";
    // Браузерный агент обязателен: с «SLMM/1.0» веб-версия отдаёт заглушку.
    std::string userAgent =
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
        "Chrome/124.0.0.0 Safari/537.36";
    std::string acceptLanguage = "en-US,en;q=0.9";
    // Сколько последних JS-бандлов перебирать: ключ обычно в конце списка.
    int maxScripts = 12;
    // Прокси задаётся у транспорта через applyProxy. WinHTTP понимает
    // http:// и https://; socks5:// разбирается, но WinHTTP его не умеет —
    // для SOCKS5 нужен локальный HTTP-мост или WARP в режиме HTTPS-прокси.
    std::string proxy;
    std::function<void(const std::string&)> applyProxy;
};

// Чистый разбор: HTML -> адреса JS-бандлов в порядке появления, без повторов.
std::vector<std::string> scScriptUrlsFromHtml(std::string_view html);
// Чистый разбор: JS -> client_id из 32 букв и цифр; пустая строка — не найден.
std::string scClientIdFromJs(std::string_view js);
// Чистый разбор: ответ /resolve -> транскодинг. Приоритет у progressive,
// если его нет — hls. Ошибка, когда media или transcodings отсутствуют.
bool parseScTranscodings(std::string_view json, ScTranscoding& out, std::string& error);

class SoundCloudResolver {
public:
    explicit SoundCloudResolver(net::HttpClient& http, SoundCloudResolverOptions options = {});

    // Ключ из кэша, а если кэш пуст — из веб-версии. Потокобезопасно: сеть
    // за ключом ходит один поток, остальные ждут и получают тот же ключ.
    bool ensureClientId(std::string& error);
    // Принудительно перечитать ключ из веб-версии и обновить кэш.
    bool fetchClientId(std::string& error);
    // Копия кэша: пустая строка — ключа ещё нет.
    std::string clientId() const;
    // Забыть ключ: следующий ensureClientId возьмёт свежий.
    void invalidateClientId();
    // Подставить ключ вручную (например, из настроек), не ходя за бандлами.
    void setClientId(std::string clientId);

    // Ссылка на страницу трека -> прямая ссылка на поток. На 401/403 один раз
    // сбрасывает кэш, берёт свежий ключ и повторяет запрос.
    bool resolveStreamUrl(const std::string& trackUrl, ScStreamResult& out);
    // То же в фоновом потоке: интерфейс и аудиопоток не ждут сеть.
    std::future<ScStreamResult> resolveStreamUrlAsync(std::string trackUrl);

private:
    bool get(const std::string& url, const std::string& accept, net::HttpResponse& response, std::string& error);
    bool scanBundles(std::string& clientId, std::string& error);
    bool resolveOnce(const std::string& trackUrl, const std::string& clientId, ScStreamResult& out, int& status);
    void applyProxyOnce();

    net::HttpClient& http_;
    SoundCloudResolverOptions options_;

    mutable std::mutex mutex_;  // clientId_
    std::string clientId_;
    std::mutex fetchMutex_;  // один поход за ключом за раз
    std::once_flag proxyOnce_;
};

}  // namespace source
}  // namespace slmm
