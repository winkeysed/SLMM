#pragma once

// Сетевой слой: политика запросов, ретраи, редиректы, лимиты ответа,
// прогресс и отмена. Настоящая сеть живёт в транспорте (src/platform/win_net.*),
// поэтому весь этот код проверяется без интернета — на подставном транспорте.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "net/url.h"

namespace slmm {
namespace net {

// ---------------------------------------------------------------------------
// Ошибки сети
// ---------------------------------------------------------------------------

// Причина сбоя запроса. Каждому виду соответствует своё понятное сообщение:
// пользователь должен видеть, что именно сломалось.
enum class HttpErrorKind {
    None,
    InvalidUrl,
    DnsError,
    ConnectTimeout,
    ReceiveTimeout,
    TlsError,
    ConnectionLost,
    ProxyError,
    NotFound,
    ClientError,
    RateLimited,
    ServerError,
    ResponseTooLarge,
    Cancelled,
    FileError,
    Unknown
};

// Имя вида ошибки для журнала.
const char* httpErrorKindName(HttpErrorKind kind);
// Текст ошибки для интерфейса и журнала.
std::string httpErrorMessage(HttpErrorKind kind, int status);
// Вид ошибки по коду ответа: 404, 429, 4xx, 5xx.
HttpErrorKind errorKindForStatus(int status);
// Повторять ли запрос при такой ошибке.
bool isRetryableError(HttpErrorKind kind);

// ---------------------------------------------------------------------------
// Запрос и ответ
// ---------------------------------------------------------------------------

struct HttpHeader {
    std::string name;
    std::string value;
};

enum class HttpMethod { Get, Head, Post };
const char* httpMethodName(HttpMethod method);

struct HttpRequest {
    HttpMethod method = HttpMethod::Get;
    std::string url;
    std::vector<HttpHeader> headers;
    std::string body;
    std::vector<QueryParam> form;  // непустой — уходит как form-urlencoded
    long long rangeStart = -1;     // -1 — без диапазона
    long long rangeEnd = -1;       // включительно, -1 — до конца
    bool followRedirects = true;
    int maxRedirects = 5;
};

struct HttpResponse {
    int status = 0;
    std::vector<HttpHeader> headers;
    std::string body;
    bool bodyTruncated = false;

    // Значение заголовка без учёта регистра имени.
    std::string headerValue(std::string_view name) const;
    bool hasHeader(std::string_view name) const;
};

// Разбор сырого блока заголовков: строки «Name: value».
std::vector<HttpHeader> parseHeaderBlock(std::string_view raw);
// Значение заголовка без учёта регистра имени.
std::string headerValue(const std::vector<HttpHeader>& headers, std::string_view name);
bool headerHas(const std::vector<HttpHeader>& headers, std::string_view name);
// Content-Range: «bytes 100-199/12345» — начало, конец и размер.
bool parseContentRange(std::string_view header, long long& first, long long& last, long long& total);
// Диапазон для заголовка Range: «bytes=100-199».
std::string formatRangeHeader(long long first, long long last);

// ---------------------------------------------------------------------------
// Транспорт
// ---------------------------------------------------------------------------

// Единственное место, где живёт настоящая сеть. Реализация — WinHTTP.
class IHttpTransport {
public:
    virtual ~IHttpTransport() = default;

    // Открывает соединение и отправляет запрос. false — запрос не ушёл.
    virtual bool open(const HttpRequest& request, HttpErrorKind& error, std::string& message) = 0;
    // Читает следующий кусок тела. 0 — конец, -1 — ошибка.
    virtual long long read(char* buffer, std::size_t size, HttpErrorKind& error, std::string& message) = 0;
    virtual int status() const = 0;
    virtual std::string header(std::string_view name) const = 0;
    virtual std::vector<HttpHeader> headers() const = 0;
    virtual void close() = 0;
};

// ---------------------------------------------------------------------------
// Клиент
// ---------------------------------------------------------------------------

struct HttpSettings {
    int connectTimeoutMs = 15000;
    int receiveTimeoutMs = 30000;
    int requestBudgetMs = 120000;
    int retries = 3;               // повторов после первой попытки
    int retryBaseDelayMs = 1000;   // задержки 1 с, 2 с, 4 с
    std::string userAgent = "SLMM/1.0";
    std::string accept = "*/*";
    std::size_t maxBodyBytes = 8u << 20;
    // Пауза перед повтором. По умолчанию — сон, в тестах подменяется.
    std::function<void(int delayMs)> waitBeforeRetry;
};

struct HttpOptions {
    std::vector<HttpHeader> headers;
    std::string body;
    std::vector<QueryParam> form;
    long long rangeStart = -1;
    long long rangeEnd = -1;
    std::size_t maxBodyBytes = 0;  // 0 — взять из настроек
    bool followRedirects = true;
    int maxRedirects = 0;          // 0 — взять из настроек
    // true — запрос прервать.
    std::function<bool()> cancelled;
    // Прогресс: получено байт и всего байт (0 — размер неизвестен).
    std::function<void(std::uint64_t received, std::uint64_t total)> progress;
};

// Забирает тело ответа. Используется и строкой, и файлом.
class IBodySink {
public:
    virtual ~IBodySink() = default;
    virtual bool write(const char* data, std::size_t size) = 0;
    // Начало новой попытки: файл обрезается, строка очищается.
    virtual bool reset() = 0;
};

class HttpClient {
public:
    HttpClient(IHttpTransport& transport, HttpSettings settings = {});

    const HttpSettings& settings() const { return settings_; }
    void setSettings(HttpSettings settings) { settings_ = std::move(settings); }

    bool get(const std::string& url, HttpResponse& response, HttpOptions options = {}, std::string* error = nullptr);
    bool head(const std::string& url, HttpResponse& response, HttpOptions options = {}, std::string* error = nullptr);
    bool post(const std::string& url, const std::string& body, HttpResponse& response, HttpOptions options = {},
              std::string* error = nullptr);

    // Скачивание в файл: тело пишется на диск, а не в память. При сбое
    // недокачанный файл удаляется.
    bool download(const std::string& url, const std::filesystem::path& path, HttpOptions options = {},
                  std::string* error = nullptr);

private:
    bool run(const HttpRequest& request, const HttpOptions& options, IBodySink& sink, HttpResponse& response,
             std::string& error);
    bool attempt(const HttpRequest& request, const HttpOptions& options, IBodySink& sink, HttpResponse& response,
                 HttpErrorKind& kind, std::string& error);
    void applyHeaders(HttpRequest& request, const HttpOptions& options) const;

    IHttpTransport& transport_;
    HttpSettings settings_;
};

}  // namespace net
}  // namespace slmm
