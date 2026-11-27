#include "platform/net_transport.h"

#include <utility>

#include "core/proxy_config.h"

namespace slmm {
namespace platform {

bool shouldFallBack(net::HttpErrorKind error) {
    // TLS — Schannel не смог начать защищённое соединение (частая причина:
    // в системе нет настроек TLS). Unknown — WinHTTP не дал даже завести
    // сессию; тоже пробуем другой backend.
    return error == net::HttpErrorKind::TlsError || error == net::HttpErrorKind::Unknown;
}

FallbackTransport::FallbackTransport(net::IHttpTransport& primary, net::IHttpTransport* backup)
    : primary_(primary), backup_(backup) {}

void FallbackTransport::useBackup(bool active) {
    const bool next = active && backup_ != nullptr;
    if (next == backupActive_) return;
    backupActive_ = next;
    if (next) ++switches_;
}

bool FallbackTransport::open(const net::HttpRequest& request, net::HttpErrorKind& error, std::string& message) {
    if (backupActive_) return backup_->open(request, error, message);

    if (primary_.open(request, error, message)) return true;
    if (!backup_ || !shouldFallBack(error)) return false;

    // WinHTTP мог успеть открыть сессию или запрос: закрываем, чтобы запасной
    // backend не работал поверх полуоткрытого состояния.
    primary_.close();
    const net::HttpErrorKind primaryError = error;
    const std::string primaryMessage = message;
    if (!backup_->open(request, error, message)) {
        // В журнал и интерфейс попадает обе причины: иначе по тексту OpenSSL
        // не понять, что именно сломалось в WinHTTP.
        error = primaryError;
        message = primaryMessage.empty() ? message : primaryMessage + " (OpenSSL: " + message + ")";
        return false;
    }
    backupActive_ = true;
    ++switches_;
    return true;
}

long long FallbackTransport::read(char* buffer, std::size_t size, net::HttpErrorKind& error, std::string& message) {
    return backupActive_ ? backup_->read(buffer, size, error, message) : primary_.read(buffer, size, error, message);
}

int FallbackTransport::status() const { return backupActive_ ? backup_->status() : primary_.status(); }

std::string FallbackTransport::header(std::string_view name) const {
    return backupActive_ ? backup_->header(name) : primary_.header(name);
}

std::vector<net::HttpHeader> FallbackTransport::headers() const {
    return backupActive_ ? backup_->headers() : primary_.headers();
}

void FallbackTransport::close() {
    primary_.close();
    if (backup_) backup_->close();
}

DefaultTransport::DefaultTransport() : route_(winhttp_, OpenSslTransport::available() ? &openssl_ : nullptr) {}

void DefaultTransport::setTimeouts(int connectTimeoutMs, int receiveTimeoutMs) {
    winhttp_.setTimeouts(connectTimeoutMs, receiveTimeoutMs);
    openssl_.setTimeouts(connectTimeoutMs, receiveTimeoutMs);
}

void DefaultTransport::setUserAgent(std::string userAgent) {
    winhttp_.setUserAgent(userAgent);
    openssl_.setUserAgent(std::move(userAgent));
}

void DefaultTransport::setProxy(std::string proxy) {
    winhttp_.setProxy(proxy);
    openssl_.setProxy(proxy);

    const ProxySpec spec = parseProxy(proxy);
    const bool socks = spec.valid && spec.mode == ProxyMode::Socks5;
    preferOpenSsl_ = socks && OpenSslTransport::available();
    route_.useBackup(preferOpenSsl_);
}

void DefaultTransport::setProxyBypass(std::string bypass) {
    winhttp_.setProxyBypass(bypass);
    openssl_.setProxyBypass(std::move(bypass));
}

std::string DefaultTransport::tlsVersion() const {
    return usingOpenSsl() ? openssl_.tlsVersion() : winhttp_.tlsVersion();
}

std::string DefaultTransport::backendName() const { return usingOpenSsl() ? "OpenSSL" : "WinHTTP"; }

bool DefaultTransport::usingOpenSsl() const { return preferOpenSsl_ || route_.backupActive(); }

bool DefaultTransport::open(const net::HttpRequest& request, net::HttpErrorKind& error, std::string& message) {
    return route_.open(request, error, message);
}

long long DefaultTransport::read(char* buffer, std::size_t size, net::HttpErrorKind& error, std::string& message) {
    return route_.read(buffer, size, error, message);
}

int DefaultTransport::status() const { return route_.status(); }

std::string DefaultTransport::header(std::string_view name) const { return route_.header(name); }

std::vector<net::HttpHeader> DefaultTransport::headers() const { return route_.headers(); }

void DefaultTransport::close() { route_.close(); }

}  // namespace platform
}  // namespace slmm
