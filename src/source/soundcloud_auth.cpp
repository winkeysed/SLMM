#include "source/soundcloud_auth.h"

#include <vector>

#include "net/url.h"

namespace slmm {
namespace source {
namespace {

std::string formField(std::string_view name, std::string_view value) {
    return std::string(name) + "=" + net::encodeFormValue(value);
}

bool postToken(net::HttpClient& http, const SoundCloudAuthConfig& config, const std::string& body, long long nowMs,
               ScTokens& tokens, std::string& error) {
    net::HttpOptions options;
    options.headers.push_back(net::HttpHeader{"Content-Type", "application/x-www-form-urlencoded"});
    options.headers.push_back(net::HttpHeader{"Accept", "application/json"});

    net::HttpResponse response;
    if (!http.post(config.tokenUrl, body, response, options, &error)) {
        const std::string detail(scErrorKindName(scErrorKindForStatus(response.status)));
        if (!detail.empty() && detail != "none") {
            error = "SoundCloud: " + std::string(detail) + " (" + std::to_string(response.status) + ")";
        }
        return false;
    }
    return parseScTokenResponse(response.body, tokens, nowMs, error);
}

}  // namespace

std::string soundcloudAuthorizationUrl(const SoundCloudAuthConfig& config, std::string_view codeChallenge,
                                       std::string_view state) {
    std::vector<net::QueryParam> params = {
        {"client_id", config.clientId},
        {"redirect_uri", config.redirectUri},
        {"response_type", "code"},
        {"code_challenge", std::string(codeChallenge)},
        {"code_challenge_method", "S256"},
    };
    if (!state.empty()) params.push_back({"state", std::string(state)});
    return config.authorizeUrl + "?" + net::buildQuery(params);
}

bool soundcloudClientCredentials(net::HttpClient& http, const SoundCloudAuthConfig& config, long long nowMs,
                                 ScTokens& tokens, std::string& error) {
    std::string body = formField("grant_type", "client_credentials");
    body += "&" + formField("client_id", config.clientId);
    if (!config.clientSecret.empty()) body += "&" + formField("client_secret", config.clientSecret);
    return postToken(http, config, body, nowMs, tokens, error);
}

bool soundcloudExchangeCode(net::HttpClient& http, const SoundCloudAuthConfig& config, std::string_view code,
                            std::string_view verifier, long long nowMs, ScTokens& tokens, std::string& error) {
    std::string body = formField("grant_type", "authorization_code");
    body += "&" + formField("client_id", config.clientId);
    if (!config.clientSecret.empty()) body += "&" + formField("client_secret", config.clientSecret);
    body += "&" + formField("code", code);
    body += "&" + formField("redirect_uri", config.redirectUri);
    body += "&" + formField("code_verifier", verifier);
    return postToken(http, config, body, nowMs, tokens, error);
}

bool soundcloudRefreshToken(net::HttpClient& http, const SoundCloudAuthConfig& config, long long nowMs,
                            ScTokens& tokens, std::string& error) {
    if (tokens.refreshToken.empty()) {
        error = "нет refresh-токена для обновления";
        return false;
    }
    std::string body = formField("grant_type", "refresh_token");
    body += "&" + formField("client_id", config.clientId);
    if (!config.clientSecret.empty()) body += "&" + formField("client_secret", config.clientSecret);
    body += "&" + formField("refresh_token", tokens.refreshToken);

    ScTokens fresh;
    if (!postToken(http, config, body, nowMs, fresh, error)) return false;
    // Refresh-токен одноразовый: если сервер выдал новый — заменяем старый.
    tokens.accessToken = fresh.accessToken;
    if (!fresh.refreshToken.empty()) tokens.refreshToken = fresh.refreshToken;
    if (!fresh.tokenType.empty()) tokens.tokenType = fresh.tokenType;
    if (!fresh.scope.empty()) tokens.scope = fresh.scope;
    tokens.expiresAtMs = fresh.expiresAtMs;
    return true;
}

}  // namespace source
}  // namespace slmm
