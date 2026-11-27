#pragma once

// OAuth 2.1 + PKCE для SoundCloud. Два потока: Client Credentials для публичного
// поиска/стриминга и Authorization Code (с PKCE) для личных плейлистов. Токены
// возвращаются наружу и кэшируются вызывающим кодом; здесь только getting.

#include <string>
#include <string_view>

#include "net/http_client.h"
#include "source/soundcloud_api.h"

namespace slmm {
namespace source {

struct SoundCloudAuthConfig {
    std::string clientId;
    std::string clientSecret;
    std::string redirectUri = "http://127.0.0.1:8899/callback";
    std::string authorizeUrl = "https://soundcloud.com/connect";
    std::string apiBase = "https://api.soundcloud.com";
    std::string tokenUrl = "https://api.soundcloud.com/oauth2/token";
};

// Адрес, который открывается в браузере. code_challenge уже посчитан как
// BASE64URL(SHA256(verifier)) — S256 из RFC 7636.
std::string soundcloudAuthorizationUrl(const SoundCloudAuthConfig& config, std::string_view codeChallenge,
                                       std::string_view state);

// Client Credentials: публичный доступ, токен без refresh_token.
bool soundcloudClientCredentials(net::HttpClient& http, const SoundCloudAuthConfig& config, long long nowMs,
                                 ScTokens& tokens, std::string& error);

// Authorization Code + PKCE: обмен кода на токены (client_secret опционален).
bool soundcloudExchangeCode(net::HttpClient& http, const SoundCloudAuthConfig& config, std::string_view code,
                            std::string_view verifier, long long nowMs, ScTokens& tokens, std::string& error);

// Refresh: обновляет access_token; если сервер выдал новый refresh — берём его.
bool soundcloudRefreshToken(net::HttpClient& http, const SoundCloudAuthConfig& config, long long nowMs,
                            ScTokens& tokens, std::string& error);

}  // namespace source
}  // namespace slmm
