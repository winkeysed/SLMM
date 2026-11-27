#include "net/http_client.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <thread>

namespace slmm {
namespace net {
namespace {

constexpr std::size_t kChunkSize = 64 * 1024;
// Ошибка 4xx: тело нужно для сообщения, но много его читать не стоит.
constexpr std::size_t kErrorBodyLimit = 64 * 1024;

bool equalsIgnoreCase(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(left[i]);
        const unsigned char b = static_cast<unsigned char>(right[i]);
        const unsigned char la = (a >= 'A' && a <= 'Z') ? static_cast<unsigned char>(a - 'A' + 'a') : a;
        const unsigned char lb = (b >= 'A' && b <= 'Z') ? static_cast<unsigned char>(b - 'A' + 'a') : b;
        if (la != lb) return false;
    }
    return true;
}

bool isRedirectStatus(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

bool isIdempotent(HttpMethod method) { return method == HttpMethod::Get || method == HttpMethod::Head; }

std::uint64_t parseLength(const std::string& text) {
    if (text.empty()) return 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
    if (end == text.c_str()) return 0;
    return static_cast<std::uint64_t>(value);
}

// Тело ответа целиком в памяти: так отдаёт API каталога.
class StringSink : public IBodySink {
public:
    bool write(const char* data, std::size_t size) override {
        text_.append(data, size);
        return true;
    }
    bool reset() override {
        text_.clear();
        return true;
    }
    const std::string& text() const { return text_; }

private:
    std::string text_;
};

// Тело ответа на диск: так качается аудиофайл.
class FileSink : public IBodySink {
public:
    explicit FileSink(std::filesystem::path path) : path_(std::move(path)) {}

    bool reset() override {
        stream_.close();
        stream_.clear();
        stream_.open(path_, std::ios::out | std::ios::binary | std::ios::trunc);
        return static_cast<bool>(stream_);
    }

    bool write(const char* data, std::size_t size) override {
        if (!stream_) return false;
        stream_.write(data, static_cast<std::streamsize>(size));
        return static_cast<bool>(stream_);
    }

    void finish() {
        stream_.flush();
        stream_.close();
    }

private:
    std::filesystem::path path_;
    std::ofstream stream_;
};

}  // namespace

// ---------------------------------------------------------------------------
// Ошибки
// ---------------------------------------------------------------------------

const char* httpErrorKindName(HttpErrorKind kind) {
    switch (kind) {
        case HttpErrorKind::None: return "none";
        case HttpErrorKind::InvalidUrl: return "invalid-url";
        case HttpErrorKind::DnsError: return "dns";
        case HttpErrorKind::ConnectTimeout: return "connect-timeout";
        case HttpErrorKind::ReceiveTimeout: return "receive-timeout";
        case HttpErrorKind::TlsError: return "tls";
        case HttpErrorKind::ConnectionLost: return "connection-lost";
        case HttpErrorKind::ProxyError: return "proxy";
        case HttpErrorKind::NotFound: return "not-found";
        case HttpErrorKind::ClientError: return "client-error";
        case HttpErrorKind::RateLimited: return "rate-limited";
        case HttpErrorKind::ServerError: return "server-error";
        case HttpErrorKind::ResponseTooLarge: return "response-too-large";
        case HttpErrorKind::Cancelled: return "cancelled";
        case HttpErrorKind::FileError: return "file-error";
        case HttpErrorKind::Unknown: return "unknown";
    }
    return "unknown";
}

std::string httpErrorMessage(HttpErrorKind kind, int status) {
    switch (kind) {
        case HttpErrorKind::None: return "";
        case HttpErrorKind::InvalidUrl: return "неверный адрес";
        case HttpErrorKind::DnsError: return "сервер не найден";
        case HttpErrorKind::ConnectTimeout: return "превышено время ожидания соединения";
        case HttpErrorKind::ReceiveTimeout: return "сервер не отдал данные вовремя";
        case HttpErrorKind::TlsError: return "ошибка защищённого соединения";
        case HttpErrorKind::ConnectionLost: return "соединение оборвалось";
        case HttpErrorKind::ProxyError: return "прокси не отвечает";
        case HttpErrorKind::NotFound: return "не найдено (404)";
        case HttpErrorKind::ClientError: return "запрос отклонён (4xx)";
        case HttpErrorKind::RateLimited: return "слишком много запросов (429)";
        case HttpErrorKind::ServerError: return "ошибка сервера (5xx)";
        case HttpErrorKind::ResponseTooLarge: return "ответ слишком большой";
        case HttpErrorKind::Cancelled: return "загрузка отменена";
        case HttpErrorKind::FileError: return "не удалось записать файл";
        case HttpErrorKind::Unknown: break;
    }
    if (status > 0) return "ошибка сети (" + std::to_string(status) + ")";
    return "ошибка сети";
}

HttpErrorKind errorKindForStatus(int status) {
    if (status == 404) return HttpErrorKind::NotFound;
    if (status == 429) return HttpErrorKind::RateLimited;
    if (status >= 500) return HttpErrorKind::ServerError;
    if (status >= 400) return HttpErrorKind::ClientError;
    return HttpErrorKind::None;
}

bool isRetryableError(HttpErrorKind kind) {
    switch (kind) {
        case HttpErrorKind::ConnectTimeout:
        case HttpErrorKind::ReceiveTimeout:
        case HttpErrorKind::ConnectionLost:
        case HttpErrorKind::DnsError:
        case HttpErrorKind::RateLimited:
        case HttpErrorKind::ServerError: return true;
        default: return false;
    }
}

// ---------------------------------------------------------------------------
// Заголовки
// ---------------------------------------------------------------------------

std::vector<HttpHeader> parseHeaderBlock(std::string_view raw) {
    std::vector<HttpHeader> headers;
    std::size_t position = 0;
    while (position < raw.size()) {
        std::size_t end = raw.find('\n', position);
        if (end == std::string_view::npos) end = raw.size();
        std::string_view line = raw.substr(position, end - position);
        position = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) break;  // дальше идёт тело ответа, а не заголовки
        const std::size_t colon = line.find(':');
        if (colon == std::string_view::npos) continue;
        std::string_view name = line.substr(0, colon);
        std::string_view value = line.substr(colon + 1);
        while (!name.empty() && (name.front() == ' ' || name.front() == '\t')) name.remove_prefix(1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
        if (name.empty()) continue;
        headers.push_back(HttpHeader{std::string(name), std::string(value)});
    }
    return headers;
}

std::string headerValue(const std::vector<HttpHeader>& headers, std::string_view name) {
    for (const HttpHeader& header : headers) {
        if (equalsIgnoreCase(header.name, name)) return header.value;
    }
    return std::string();
}

bool headerHas(const std::vector<HttpHeader>& headers, std::string_view name) {
    for (const HttpHeader& header : headers) {
        if (equalsIgnoreCase(header.name, name)) return true;
    }
    return false;
}

std::string HttpResponse::headerValue(std::string_view name) const { return net::headerValue(headers, name); }

bool HttpResponse::hasHeader(std::string_view name) const { return net::headerHas(headers, name); }

bool parseContentRange(std::string_view header, long long& first, long long& last, long long& total) {
    std::string_view text = header;
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    if (text.compare(0, 6, "bytes ") != 0) return false;
    text.remove_prefix(6);
    const std::size_t slash = text.find('/');
    if (slash == std::string_view::npos) return false;
    const std::string_view range = text.substr(0, slash);
    const std::string_view size = text.substr(slash + 1);
    const std::size_t dash = range.find('-');
    if (dash == std::string_view::npos) return false;

    const auto toNumber = [](std::string_view part, long long& out) {
        if (part.empty()) return false;
        long long value = 0;
        for (const char c : part) {
            if (c < '0' || c > '9') return false;
            value = value * 10 + (c - '0');
        }
        out = value;
        return true;
    };

    long long begin = 0;
    long long end = 0;
    if (!toNumber(range.substr(0, dash), begin)) return false;
    if (!toNumber(range.substr(dash + 1), end)) return false;
    first = begin;
    last = end;

    if (size == "*") {
        total = -1;
        return true;
    }
    long long totalValue = 0;
    if (!toNumber(size, totalValue)) return false;
    total = totalValue;
    return true;
}

std::string formatRangeHeader(long long first, long long last) {
    std::string out = "bytes=";
    out += std::to_string(first);
    out += '-';
    if (last >= 0) out += std::to_string(last);
    return out;
}

const char* httpMethodName(HttpMethod method) {
    switch (method) {
        case HttpMethod::Get: return "GET";
        case HttpMethod::Head: return "HEAD";
        case HttpMethod::Post: return "POST";
    }
    return "GET";
}

// ---------------------------------------------------------------------------
// Клиент
// ---------------------------------------------------------------------------

HttpClient::HttpClient(IHttpTransport& transport, HttpSettings settings)
    : transport_(transport), settings_(std::move(settings)) {}

void HttpClient::applyHeaders(HttpRequest& request, const HttpOptions& options) const {
    const auto setHeader = [&request](const std::string& name, const std::string& value) {
        for (HttpHeader& header : request.headers) {
            if (equalsIgnoreCase(header.name, name)) {
                header.value = value;
                return;
            }
        }
        request.headers.push_back(HttpHeader{name, value});
    };

    if (!settings_.userAgent.empty()) setHeader("User-Agent", settings_.userAgent);
    if (!settings_.accept.empty()) setHeader("Accept", settings_.accept);
    for (const HttpHeader& header : options.headers) setHeader(header.name, header.value);

    const long long first = options.rangeStart >= 0 ? options.rangeStart : request.rangeStart;
    const long long last = options.rangeEnd >= 0 ? options.rangeEnd : request.rangeEnd;
    if (first >= 0) setHeader("Range", formatRangeHeader(first, last));

    if (!options.body.empty()) request.body = options.body;
    if (!options.form.empty()) {
        request.body = buildQuery(options.form);
        setHeader("Content-Type", "application/x-www-form-urlencoded");
    }
}

bool HttpClient::attempt(const HttpRequest& request, const HttpOptions& options, IBodySink& sink,
                         HttpResponse& response, HttpErrorKind& kind, std::string& error) {
    const bool follow = options.followRedirects && request.followRedirects;
    const int maxRedirects = options.maxRedirects > 0 ? options.maxRedirects : request.maxRedirects;
    const std::size_t limit = options.maxBodyBytes > 0 ? options.maxBodyBytes : settings_.maxBodyBytes;

    HttpRequest current = request;
    std::string currentUrl = request.url;
    int redirects = 0;

    while (true) {
        if (options.cancelled && options.cancelled()) {
            kind = HttpErrorKind::Cancelled;
            error = httpErrorMessage(kind, 0);
            return false;
        }

        HttpRequest attemptRequest = current;
        attemptRequest.url = currentUrl;
        applyHeaders(attemptRequest, options);

        if (!sink.reset()) {
            kind = HttpErrorKind::FileError;
            error = httpErrorMessage(kind, 0);
            return false;
        }

        if (!transport_.open(attemptRequest, kind, error)) return false;

        const int status = transport_.status();
        response.status = status;
        response.headers = transport_.headers();

        if (isRedirectStatus(status) && follow && redirects < maxRedirects) {
            const std::string location = transport_.header("Location");
            transport_.close();
            if (location.empty()) {
                kind = HttpErrorKind::Unknown;
                error = "сервер ответил редиректом без адреса";
                return false;
            }
            const std::string next = resolveRedirect(currentUrl, location);
            if (next == currentUrl) {
                kind = HttpErrorKind::Unknown;
                error = "редирект ведёт на тот же адрес";
                return false;
            }
            // 303 и 301/302 для POST превращают запрос в GET без тела.
            if (status == 303 || ((status == 301 || status == 302) && current.method == HttpMethod::Post)) {
                current.method = HttpMethod::Get;
                current.body.clear();
                current.form.clear();
            }
            currentUrl = next;
            ++redirects;
            continue;
        }

        const bool bad = status >= 400;
        const std::size_t readLimit =
            bad ? (limit > 0 ? std::min<std::size_t>(limit, kErrorBodyLimit) : kErrorBodyLimit) : limit;
        const std::uint64_t total = parseLength(headerValue(response.headers, "Content-Length"));

        std::uint64_t received = 0;
        bool truncated = false;
        char buffer[kChunkSize];

        while (true) {
            if (options.cancelled && options.cancelled()) {
                transport_.close();
                kind = HttpErrorKind::Cancelled;
                error = httpErrorMessage(kind, 0);
                return false;
            }
            const long long got = transport_.read(buffer, sizeof buffer, kind, error);
            if (got < 0) {
                transport_.close();
                return false;
            }
            if (got == 0) break;

            const std::uint64_t before = received;
            received += static_cast<std::uint64_t>(got);

            if (readLimit > 0 && received > readLimit) {
                // Лишнее не пишем: ответ больше лимита — это ошибка.
                const std::size_t allowed =
                    before < readLimit ? static_cast<std::size_t>(readLimit - before) : std::size_t(0);
                if (allowed > 0) {
                    if (!bad && !sink.write(buffer, allowed)) {
                        transport_.close();
                        kind = HttpErrorKind::FileError;
                        error = httpErrorMessage(kind, 0);
                        return false;
                    }
                }
                truncated = true;
                break;
            }

            if (bad) {
                // Тело ошибки в файл не пишем: там должен лежать аудиофайл.
            } else if (!sink.write(buffer, static_cast<std::size_t>(got))) {
                transport_.close();
                kind = HttpErrorKind::FileError;
                error = httpErrorMessage(kind, 0);
                return false;
            }
            if (options.progress) options.progress(received, total);
        }
        transport_.close();
        response.bodyTruncated = truncated;

        if (bad) {
            kind = errorKindForStatus(status);
            error = httpErrorMessage(kind, status);
            return false;
        }
        if (truncated) {
            kind = HttpErrorKind::ResponseTooLarge;
            error = httpErrorMessage(kind, status);
            return false;
        }
        return true;
    }
}

bool HttpClient::run(const HttpRequest& request, const HttpOptions& options, IBodySink& sink, HttpResponse& response,
                     std::string& error) {
    Url parsed;
    if (!parseUrl(request.url, parsed) || parsed.opaque || parsed.host.empty()) {
        error = httpErrorMessage(HttpErrorKind::InvalidUrl, 0);
        return false;
    }

    const int attempts = std::max(1, settings_.retries + 1);
    const bool mayRetry = isIdempotent(request.method);
    const auto started = std::chrono::steady_clock::now();

    HttpErrorKind kind = HttpErrorKind::Unknown;
    for (int index = 0; index < attempts; ++index) {
        // Общий бюджет запроса: повторы не должны тянуть его в бесконечность.
        if (settings_.requestBudgetMs > 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - started)
                                     .count();
            if (elapsed > settings_.requestBudgetMs) {
                error = "превышено время запроса";
                return false;
            }
        }
        std::string attemptError;
        kind = HttpErrorKind::Unknown;
        if (attempt(request, options, sink, response, kind, attemptError)) return true;

        const bool canRetry = mayRetry && isRetryableError(kind) && index + 1 < attempts;
        if (!canRetry) {
            error = attemptError.empty() ? httpErrorMessage(kind, response.status) : attemptError;
            return false;
        }

        int delay = std::max(0, settings_.retryBaseDelayMs);
        for (int step = 0; step < index; ++step) delay *= 2;
        if (settings_.waitBeforeRetry) {
            settings_.waitBeforeRetry(delay);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        }
    }
    error = httpErrorMessage(kind, response.status);
    return false;
}

bool HttpClient::get(const std::string& url, HttpResponse& response, HttpOptions options, std::string* error) {
    HttpRequest request;
    request.method = HttpMethod::Get;
    request.url = url;
    StringSink sink;
    std::string message;
    if (!run(request, options, sink, response, message)) {
        if (error) *error = message;
        return false;
    }
    response.body = sink.text();
    return true;
}

bool HttpClient::head(const std::string& url, HttpResponse& response, HttpOptions options, std::string* error) {
    HttpRequest request;
    request.method = HttpMethod::Head;
    request.url = url;
    StringSink sink;
    std::string message;
    if (!run(request, options, sink, response, message)) {
        if (error) *error = message;
        return false;
    }
    response.body = sink.text();
    return true;
}

bool HttpClient::post(const std::string& url, const std::string& body, HttpResponse& response, HttpOptions options,
                      std::string* error) {
    HttpRequest request;
    request.method = HttpMethod::Post;
    request.url = url;
    request.body = body;
    StringSink sink;
    std::string message;
    if (!run(request, options, sink, response, message)) {
        if (error) *error = message;
        return false;
    }
    response.body = sink.text();
    return true;
}

bool HttpClient::download(const std::string& url, const std::filesystem::path& path, HttpOptions options,
                          std::string* error) {
    HttpRequest request;
    request.method = HttpMethod::Get;
    request.url = url;

    FileSink sink(path);
    HttpResponse response;
    std::string message;
    const bool ok = run(request, options, sink, response, message);
    sink.finish();
    if (!ok) {
        // Недокачанный файл не оставляем: его потом не отличить от целого.
        std::error_code code;
        std::filesystem::remove(path, code);
        if (error) *error = message;
        return false;
    }
    return true;
}

}  // namespace net
}  // namespace slmm
