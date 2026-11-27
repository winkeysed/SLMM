#pragma once

// Реальный источник SoundCloud. Сеть идёт через уже готовый HttpClient, поэтому
// все сценарии (успех, 401/403/404/429, превью, blocked) проверяются офлайн на
// подставном транспорте — как и остальной сетевой слой.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/music_source.h"
#include "net/http_client.h"
#include "source/soundcloud_api.h"
#include "source/soundcloud_auth.h"
#include "source/soundcloud_resolver.h"

namespace slmm {
namespace source {

class SoundCloudSource : public IMusicSource {
public:
    explicit SoundCloudSource(net::HttpClient& http, SoundCloudAuthConfig config = {})
        : http_(http), config_(std::move(config)), resolver_(http) {}

    SourceKind kind() const override { return SourceKind::SoundCloud; }
    std::string_view name() const override { return "SoundCloud"; }
    bool enabled() const override { return enabled_; }
    void setEnabled(bool value) { enabled_ = value; }

    SoundCloudAuthConfig& config() { return config_; }
    const ScTokens& tokens() const { return tokens_; }
    void setTokens(ScTokens tokens) { tokens_ = std::move(tokens); }

    // Публичный client_id из веб-версии: публичные resolve, поиск, метаданные
    // и поток идут в api-v2 без OAuth. Пустая строка — старый путь с токеном.
    void setPublicClientId(std::string clientId);
    bool usesPublicApi() const { return !publicClientId_.empty(); }

    // IMusicSource
    bool resolve(const SourceLink& link, std::vector<SourceTrack>& out, std::string& error) override;
    bool search(const std::string& query, const SourceSearchOptions& options, SourceSearchResult& out,
                std::string& error) override;
    bool trackInfo(const std::string& id, SourceTrack& out, std::string& error) override;
    bool streamUrl(const SourceTrack& track, std::string& url, DownloadState& state, std::string& error) override;

    // Подписанный URL -> файл кэша. Прогресс тот же, что у HttpClient::download.
    // cancelled опрашивается по ходу загрузки: при остановке работника файл
    // удаляется, а не остаётся недокачанным.
    bool download(const std::string& url, const std::filesystem::path& target,
                  std::function<void(std::uint64_t, std::uint64_t)> progress, std::string& error,
                  std::function<bool()> cancelled = {});

private:
    bool ensureToken(std::string& error);
    bool refreshToken(std::string& error);
    bool authedGet(const std::string& url, bool followRedirects, net::HttpResponse& response, std::string& error);
    bool publicGet(const std::string& url, net::HttpResponse& response, std::string& error);
    std::string publicApiUrl(std::string_view path) const;

    net::HttpClient& http_;
    SoundCloudAuthConfig config_;
    ScTokens tokens_;
    bool enabled_ = true;
    std::string publicClientId_;
    std::string publicApiBase_ = "https://api-v2.soundcloud.com";
    SoundCloudResolver resolver_;
};

}  // namespace source
}  // namespace slmm
